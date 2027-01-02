#include <Arduino.h>
#include <WebServer.h>
#include <LittleFS.h>
#ifdef USE_SDIO
#include <SD_MMC.h>
#define SD_FS SD_MMC
#else
#include <SD.h>
#define SD_FS SD
#endif
#include <WiFi.h>

#include "web.h"
#include "config.h"
#include "net.h"
#include "storage.h"
#include "auth.h"
#include "ws.h"
#include "ota.h"
#include "led.h"
#include <Update.h>

#ifdef LCD_DISPLAY
#include "lcd.h"
#endif

namespace web {
namespace {

WebServer server(80);
bool      wantReboot = false;

// Upload state. WebServer drives uploads through repeated callbacks, so the
// SD lock has to be held across them rather than scoped to one function.
File   uploadFile;
bool   uploadHoldsLock = false;
String uploadError;
String uploadName;
size_t uploadBytes = 0;
size_t requestSize;									// Will hold HTTP request size for use in accurate upload percentage calculation (pct from v0.2.1 is NOT even close)
size_t uploadPercent = 0;						// Will hold actual calculated percent of completion unlike pct - new calcs after v0.2.1 may obsolete this...
// HTTPUpload::totalSize counts bytes received so far, not the expected total,
// so it cannot answer "how far along is this?". The request's Content-Length
// can: it overshoots by the multipart preamble and trailer, a few hundred
// bytes, which is why the percentage is clamped rather than trusted at the end.
size_t   uploadExpected  = 0;
uint32_t uploadStartMs   = 0;
uint32_t lastProgressMs  = 0;

void log(const char* fmt, ...) {
    char buf[192];
    va_list args;
    va_start(args, fmt);
    vsnprintf(buf, sizeof(buf), fmt, args);
    va_end(args);
    Serial.println(buf);
}

// --- helpers ---------------------------------------------------------------

String jsonEscape(const String& s) {
    String o;
    o.reserve(s.length() + 8);
    for (size_t i = 0; i < s.length(); ++i) {
        const char c = s[i];
        switch (c) {
            case '"':  o += "\\\""; break;
            case '\\': o += "\\\\"; break;
            case '\n': o += "\\n";  break;
            case '\r': o += "\\r";  break;
            case '\t': o += "\\t";  break;
            default:
                if (static_cast<uint8_t>(c) < 0x20) {
                    char b[8];
                    snprintf(b, sizeof(b), "\\u%04x", c);
                    o += b;
                } else {
                    o += c;
                }
        }
    }
    return o;
}

// Normalises a client-supplied path and refuses anything that tries to escape
// the card root.
bool safePath(const String& in, String& out) {
    String p = in;
    p.trim();
    if (p.isEmpty()) { out = "/"; return true; }
    if (!p.startsWith("/")) p = "/" + p;
    if (p.indexOf("..") >= 0) return false;
    while (p.indexOf("//") >= 0) p.replace("//", "/");
    if (p.length() > 1 && p.endsWith("/")) p.remove(p.length() - 1);
    out = p;
    return true;
}

String joinPath(const String& dir, const String& name) {
    if (dir.isEmpty() || dir == "/") return "/" + name;
    return dir + "/" + name;
}

void sendCorsHeaders() {
    String origin = server.header("Origin");
    if (origin.isEmpty() || origin == "null") {
        server.sendHeader("Access-Control-Allow-Origin", "*");
    } else {
        server.sendHeader("Access-Control-Allow-Origin", origin);
        server.sendHeader("Vary", "Origin");
    }
    server.sendHeader("Access-Control-Allow-Methods", "GET, POST, OPTIONS");
    server.sendHeader("Access-Control-Allow-Headers", "Content-Type, Authorization");
    server.sendHeader("Access-Control-Allow-Private-Network", "true");
    server.sendHeader("Access-Control-Max-Age", "86400");
}

void sendJson(int code, const String& body) {
    sendCorsHeaders();
    server.sendHeader("Cache-Control", "no-store");
    server.send(code, "application/json", body);
}

void sendOk() { sendJson(200, "{\"ok\":true}"); }

void sendError(int code, const String& message) {
    sendJson(code, String("{\"ok\":false,\"error\":\"") + jsonEscape(message) + "\"}");
}

bool requireAuth() {
    if (!auth::isRequired()) return true;
    String hdr = server.header("Authorization");
    if (auth::checkBasicAuth(hdr)) return true;
    server.sendHeader("WWW-Authenticate", "Basic realm=\"PrintDrop\"");
    sendError(401, "Authentication required");
    return false;
}

const char* contentTypeFor(const String& path) {
    if (path.endsWith(".html")) return "text/html";
    if (path.endsWith(".css"))  return "text/css";
    if (path.endsWith(".js"))   return "application/javascript";
    if (path.endsWith(".json")) return "application/json";
    if (path.endsWith(".svg"))  return "image/svg+xml";
    if (path.endsWith(".ico"))  return "image/x-icon";
    if (path.endsWith(".png"))  return "image/png";
    if (path.endsWith(".webp")) return "image/webp";
    if (path.endsWith(".woff2"))return "font/woff2";
    return "text/plain";
}

bool isUploadTooLarge() {
    if (!server.hasHeader("Content-Length")) return false;

    // Keep the String alive in local scope to prevent dangling pointer
    String headerVal = server.header("Content-Length");
    headerVal.trim(); 
    
    const char* str = headerVal.c_str();
    if (str[0] == '\0' || str[0] == '-' || str[0] == '+') return true; // Reject empty or signed

    char* end = nullptr;
    errno = 0;
    uint64_t len = strtoull(str, &end, 10);

    // Reject overflow, unparsed strings, trailing garbage, or oversized payloads
    return (errno == ERANGE || end == str || *end != '\0' || len > MAX_UPLOAD_SIZE);
}



void rejectOversizedUpload() {
    uploadError = "File too large";
    if (uploadFile) {
        uploadFile.close();
        if (!uploadName.isEmpty() && SD_FS.exists(uploadName)) SD_FS.remove(uploadName);
    }
    if (uploadHoldsLock) { storage::unlock(); uploadHoldsLock = false; }
    led::setActivity(false);
    log("[web] Rejected oversized upload");

    server.sendHeader("Connection", "close");
    sendError(413, uploadError);
    server.client().flush();
    delay(10);
    server.client().stop();
}

#ifdef LCD_DISPLAY
void handleLcdSave() {
    if (!requireAuth()) return;
    if (!server.hasArg("orient")) return sendError(400, "Missing orient");

    String oStr = server.arg("orient");
    oStr.trim();
    int oVal = oStr.toInt();
    if (oVal < 0 || oVal > 3 || (oVal == 0 && oStr != "0")) {
        return sendError(400, "Orientation must be 0..3");
    }
    uint8_t orient = static_cast<uint8_t>(oVal);

    String t0 = server.hasArg("txt0") ? server.arg("txt0") : lcd::state.lcdOrientTxt[0];
    String t1 = server.hasArg("txt1") ? server.arg("txt1") : lcd::state.lcdOrientTxt[1];
    String t2 = server.hasArg("txt2") ? server.arg("txt2") : lcd::state.lcdOrientTxt[2];
    String t3 = server.hasArg("txt3") ? server.arg("txt3") : lcd::state.lcdOrientTxt[3];

    if (!lcd::saveLCDconfig(orient, t0, t1, t2, t3)) {
        return sendError(500, "Could not save LCD settings");
    }
    sendOk();
}

void handleLcdReset() {
    if (!requireAuth()) return;
    lcd::resetLCDconfig();
    log("[lcd] reset orientation and labels to defaults");
    sendOk();
}
#endif



// --- static UI from LittleFS ----------------------------------------------

bool serveFromLittleFS(String path) {
    if (path.endsWith("/")) path += "index.html";

    // Prefer a pre-compressed copy when one was shipped.
    const String gz = path + ".gz";
    if (LittleFS.exists(gz)) {
        File f = LittleFS.open(gz, "r");
        if (!f) return false;
        server.sendHeader("Content-Encoding", "gzip");
        server.sendHeader("Cache-Control", "public, max-age=86400");
        server.streamFile(f, contentTypeFor(path));
        f.close();
        return true;
    }
    if (LittleFS.exists(path)) {
        File f = LittleFS.open(path, "r");
        if (!f) return false;
        server.sendHeader("Cache-Control", "public, max-age=86400");
        server.streamFile(f, contentTypeFor(path));
        f.close();
        return true;
    }
    return false;
}

void handleNotFound() {
    if (server.method() == HTTP_OPTIONS) {
        sendCorsHeaders();
        server.send(204);
        return;
    }
    if (serveFromLittleFS(server.uri())) return;
    // Single-page app: unknown non-API routes fall back to the shell.
    if (!server.uri().startsWith("/api/") && serveFromLittleFS("/index.html")) return;
    sendError(404, "Not found");
}

// --- API: status -----------------------------------------------------------

void handleStatus() {
    const uint64_t total = storage::totalBytes();
    const uint64_t used  = storage::usedBytes();
    const uint64_t freeB = total > used ? total - used : 0;

    String j = "{";
    j += "\"name\":\"" PRINTDROP_NAME "\",";
    j += "\"version\":\"" PRINTDROP_VERSION "\",";
    j += "\"hostname\":\"" + jsonEscape(net::hostname()) + "\",";
    j += "\"ip\":\"" + net::localIp().toString() + "\",";
    j += "\"ssid\":\"" + jsonEscape(net::currentSsid()) + "\",";
    j += "\"rssi\":" + String(net::rssi()) + ",";
    j += "\"mode\":\"" + String(net::isAccessPoint() ? "ap" : "sta") + "\",";
    j += "\"card\":{";
    j +=   "\"present\":" + String(storage::cardMounted() ? "true" : "false") + ",";
    j +=   "\"totalBytes\":" + String(total) + ",";
    j +=   "\"usedBytes\":" + String(used) + ",";
    j +=   "\"freeBytes\":" + String(freeB) + ",";
    j +=   "\"maxUploadBytes\":" + String(MAX_UPLOAD_SIZE) + ",";
    // spiHz kept for backwards compatibility; bus* is canonical on feat/sdio.
    j +=   "\"spiHz\":" + String(storage::spiFrequency()) + ",";
    j +=   "\"busHz\":" + String(storage::busFrequency()) + ",";
    j +=   "\"busMode\":\"" + String(storage::busMode()) + "\",";
    j +=   "\"busWidth\":" + String(storage::busWidth());
    j += "},";
    j += "\"usb\":{";
    j +=   "\"hostPresent\":" + String(storage::usbHostPresent() ? "true" : "false") + ",";
    j +=   "\"mediaPresent\":" + String(storage::usbMediaPresent() ? "true" : "false");
    j += "},";
    j += "\"discovery\":{";
    j +=   "\"mdns\":" + String(PRINTDROP_ENABLE_MDNS ? "true" : "false") + ",";
    j +=   "\"llmnr\":" + String(PRINTDROP_ENABLE_LLMNR ? "true" : "false");
    j += "},";
    j += "\"auth\":{";
    j +=   "\"required\":" + String(auth::isRequired() ? "true" : "false") + ",";
    j +=   "\"user\":\"" + jsonEscape(auth::currentUser()) + "\"";
    j += "},";
    j += "\"wsPort\":81,";
    j += "\"ota\":{";
    j +=   "\"enabled\":" + String(PRINTDROP_ENABLE_OTA ? "true" : "false") + ",";
    j +=   "\"version\":\"" + jsonEscape(ota::currentVersion()) + "\"";
    {
        String v, n;
        bool sdAvail = ota::checkSD(&v, &n);
        j += ",\"sdAvailable\":" + String(sdAvail ? "true" : "false");
        if (sdAvail) { j += ",\"sdVersion\":\"" + jsonEscape(v) + "\""; }
    }
    j += "},";

    String timeStr = "Not set";
    struct tm timeinfo;
    if (getLocalTime(&timeinfo, 0)) {
        char buf[40];
        strftime(buf, sizeof(buf), "%Y-%m-%d %H:%M:%S (%Z)", &timeinfo);
        timeStr = buf;
    }

    j += "\"time\":{";
    j +=   "\"current\":\"" + jsonEscape(timeStr)         + "\",";
    j +=   "\"ntp1\":\"" + jsonEscape(net::ntpServer1) + "\",";
    j +=   "\"ntp2\":\"" + jsonEscape(net::ntpServer2) + "\",";
    j +=   "\"tz\":\""   + jsonEscape(net::tzInfo)     + "\"";
    j += "},";
#ifdef LCD_DISPLAY
    j += "\"lcd\":{";
    j +=   "\"orient\":" + String(lcd::state.lcdOrient) + ",";
    j +=   "\"labels\":[";
    for (int i = 0; i < 4; ++i) {
        if (i) j += ",";
        j += "\"" + jsonEscape(lcd::state.lcdOrientTxt[i]) + "\"";
    }
    j +=   "]";
    j += "},";
#endif
    j += "\"uptimeMs\":" + String(millis());
    j += "}";
    // Push to WS clients as well
    ws::broadcastStatus(j);
    sendJson(200, j);
}

// --- API: listing ----------------------------------------------------------

void handleList() {
    if (!requireAuth()) return;
    String path;
    if (!safePath(server.arg("path"), path)) return sendError(400, "Invalid path");

    storage::Guard g(false);
    if (!g.ok()) return sendError(503, "Card busy");

    File dir = SD_FS.open(path);
    if (!dir) return sendError(404, "No such folder");
    if (!dir.isDirectory()) { dir.close(); return sendError(400, "Not a folder"); }

    String j = "{\"path\":\"" + jsonEscape(path) + "\",\"entries\":[";
    bool first = true;
    for (File f = dir.openNextFile(); f; f = dir.openNextFile()) {
        if (!first) j += ",";
        first = false;
        String name = f.name();
        // Some cores hand back a full path; the UI only wants the leaf.
        const int slash = name.lastIndexOf('/');
        if (slash >= 0) name = name.substring(slash + 1);
        j += "{\"name\":\"" + jsonEscape(name) + "\",";
        j += "\"dir\":" + String(f.isDirectory() ? "true" : "false") + ",";
        j += "\"size\":" + String((uint32_t)f.size()) + "}";
        f.close();
    }
    dir.close();
    j += "]}";
    sendJson(200, j);
}

// --- API: mutations --------------------------------------------------------

void removeRecursive(const String& path) {
    File f = SD_FS.open(path);
    if (!f) return;
    if (!f.isDirectory()) { f.close(); SD_FS.remove(path); return; }
    for (File child = f.openNextFile(); child; child = f.openNextFile()) {
        String name = child.name();
        const int slash = name.lastIndexOf('/');
        if (slash >= 0) name = name.substring(slash + 1);
        const bool isDir = child.isDirectory();
        child.close();
        if (isDir) removeRecursive(joinPath(path, name));
        else       SD_FS.remove(joinPath(path, name));
    }
    f.close();
    SD_FS.rmdir(path);
}

void handleDelete() {
    if (!requireAuth()) return;
    String path;
    if (!safePath(server.arg("path"), path)) return sendError(400, "Invalid path");
    if (path == "/") return sendError(400, "Refusing to delete the card root");

    {
        storage::Guard g(true);
        if (!g.ok()) return sendError(503, "Card busy");
        if (!SD_FS.exists(path)) return sendError(404, "No such file");

        removeRecursive(path);
        if (SD_FS.exists(path)) return sendError(500, "Delete failed");
        log("[web] deleted %s", path.c_str());
    }
    // Auto-refresh printer view so the printer re-reads the FAT without
    // requiring the user to press Eject/refresh manually.
    storage::refreshHostView();
    sendOk();
}

void handleMkdir() {
    if (!requireAuth()) return;
    String path;
    if (!safePath(server.arg("path"), path)) return sendError(400, "Invalid path");
    if (path == "/") return sendError(400, "Invalid folder name");

    {
        storage::Guard g(true);
        if (!g.ok()) return sendError(503, "Card busy");
        if (SD_FS.exists(path)) return sendError(409, "Already exists");
        if (!SD_FS.mkdir(path)) return sendError(500, "Could not create folder");
    }
    storage::refreshHostView();
    sendOk();
}

void handleRename() {
    if (!requireAuth()) return;
    String from, to;
    if (!safePath(server.arg("from"), from) || !safePath(server.arg("to"), to)) {
        return sendError(400, "Invalid path");
    }
    if (from == "/" || to == "/") return sendError(400, "Invalid path");

    {
        storage::Guard g(true);
        if (!g.ok()) return sendError(503, "Card busy");
        if (!SD_FS.exists(from)) return sendError(404, "No such file");
        if (SD_FS.exists(to))    return sendError(409, "Target already exists");
        if (!SD_FS.rename(from, to)) return sendError(500, "Rename failed");
    }
    storage::refreshHostView();
    sendOk();
}

void handleDownload() {
    if (!requireAuth()) return;
    String path;
    if (!safePath(server.arg("path"), path)) return sendError(400, "Invalid path");

    storage::Guard g(false, 20000);
    if (!g.ok()) return sendError(503, "Card busy");

    File f = SD_FS.open(path, FILE_READ);
    if (!f) return sendError(404, "No such file");
    if (f.isDirectory()) { f.close(); return sendError(400, "Is a folder"); }

    String name = path.substring(path.lastIndexOf('/') + 1);
    sendCorsHeaders();
    server.sendHeader("Content-Disposition", "attachment; filename=\"" + name + "\"");

    // Deliberately not server.streamFile(): it hands the File to
    // WiFiClient::write(Stream&), which loops `while (stream.available())` and
    // never checks whether readBytes() actually returned anything. A file whose
    // cluster chain is damaged reads 0 bytes forever, available() never falls,
    // and the loop spins on loopTask -- which takes the web server AND the
    // serial console down until someone power-cycles the board. Reproduced
    // three times; see docs/bugs.md. Send it ourselves so a failed read ends
    // the response instead.
    const size_t total = f.size();
    server.setContentLength(total);
    server.send(200, "application/octet-stream", "");

    uint8_t  buf[1024];
    size_t   sent = 0;
    while (sent < total) {
        if (!server.client().connected()) {
            log("[web] download of %s abandoned by the client at %u/%u bytes",
                path.c_str(), (unsigned)sent, (unsigned)total);
            break;
        }
        const size_t want = (total - sent) < sizeof(buf) ? (total - sent) : sizeof(buf);
        const int    got  = f.read(buf, want);
        if (got <= 0) {
            // Short body against a declared Content-Length: the client reports a
            // truncated transfer, which is what we want it to see.
            log("[web] read failed on %s at %u/%u bytes, truncating the response",
                path.c_str(), (unsigned)sent, (unsigned)total);
            break;
        }
        server.sendContent(reinterpret_cast<const char*>(buf), (size_t)got);
        sent += (size_t)got;
    }
    f.close();
}

void handleEject() {
    if (!requireAuth()) return;
    storage::refreshHostView();
    sendOk();
}

// Recovery hatch: once a host has ejected the media it keeps ejecting it, and
// re-presenting the media does not change its mind. Leaving the bus entirely
// does, and that is the only way back short of unplugging the cable.
void handleReattach() {
    if (!requireAuth()) return;
    sendOk();               // answer first; the detach takes the drive away
    storage::reattachHost();
}

// --- API: upload -----------------------------------------------------------

void handleUploadData() {
    HTTPUpload& up = server.upload();

    if (up.status == UPLOAD_FILE_START) {
        if (auth::isRequired() && !auth::checkBasicAuth(server.header("Authorization"))) {
            uploadError = "Authentication required";
            return;
        }
        // Reject immediately if Content-Length exceeds limit (before locking SD)
        if (isUploadTooLarge()) {
            rejectOversizedUpload();
            return;
        }
        led::setActivity(true);
        uploadError = "";
        uploadBytes = 0;
        uploadStartMs = millis();
        lastProgressMs = 0;
        const int declared = server.clientContentLength();
        uploadExpected = declared > 0 ? (size_t)declared : 0;

        String dir;
        // Query-string arguments are parsed before the multipart body, so this
        // is readable here (see WebServer::_parseRequest).
        if (!safePath(server.arg("path"), dir)) { uploadError = "Invalid path"; return; }

        String name = up.filename;
        const int slash = name.lastIndexOf('/');
        if (slash >= 0) name = name.substring(slash + 1);
        if (name.isEmpty()) { uploadError = "Missing filename"; return; }
        uploadName = joinPath(dir, name);

        if (!storage::lock(true, 20000)) { uploadError = "Card busy"; return; }
        uploadHoldsLock = true;

        if (SD_FS.exists(uploadName)) SD_FS.remove(uploadName);
        uploadFile = SD_FS.open(uploadName, FILE_WRITE);
        if (!uploadFile) {
            uploadError = "Could not open file for writing";
            storage::unlock();
            uploadHoldsLock = false;
        }
				requestSize = server.clientContentLength();
				log("[web] Uploading %s - total HTTP request size: %u bytes", uploadName.c_str(), requestSize);
#ifdef LCD_DISPLAY
				// Initialzie LCD display for new file upload
        lcd::state.uploadPct = 0;
        lcd::state.uploadSize = requestSize;
        lcd::state.uploadProgress = 0;
        lcd::state.lastUploadEndMs = millis();
        lcd::state.isUploading = true;
        lcd::state.uploadSuccess = false;
        lcd::state.uploadFile = uploadName.c_str();
        lcd::renderNow();
#endif


    } else if (up.status == UPLOAD_FILE_WRITE) {
        if (uploadFile && uploadError.isEmpty()) {
            // Guard against chunked uploads or spoofed Content-Length headers
            if ((uint64_t)uploadBytes + up.currentSize > MAX_UPLOAD_SIZE) {
                rejectOversizedUpload();
                return;
            }
            if (uploadFile.write(up.buf, up.currentSize) != up.currentSize) {
                uploadError = "Write failed — card full?";
            } else {
                uploadBytes += up.currentSize;
                // Every one of these numbers used to be wrong. The rate was
                // timed around the card write alone — 0-1 ms for a 1436-byte
                // chunk — so it reported the card's write speed, ~1.4 MB/s,
                // rather than the ~200 KB/s the upload was actually moving.
                // The percentage divided by HTTPUpload::totalSize, which counts
                // bytes received so far, so it sat at 100 from the first chunk;
                // the ETA compared the same two counters and was always 0.
                const uint32_t now     = millis();
                const uint32_t elapsed = now - uploadStartMs;
                uint32_t rate = 0;   // bytes/s across the whole upload
                if (elapsed > 0) {
                    rate = (uint32_t)((uint64_t)uploadBytes * 1000ULL / elapsed);
                }
                uint8_t pct = 0;
                if (uploadExpected > 0) {
                    const uint64_t p = (uint64_t)uploadBytes * 100ULL / uploadExpected;
                    pct = (uint8_t)(p > 99 ? 99 : p);   // 100 belongs to FILE_END
                }
                uint32_t eta = 0;
                if (rate > 0 && uploadExpected > uploadBytes) {
                    eta = (uint32_t)((uploadExpected - uploadBytes) / rate);
                }
                // One broadcast per chunk is ~140 websocket frames per MB, all
                // of them on the same task doing the upload.
                if (now - lastProgressMs >= UPLOAD_PROGRESS_INTERVAL_MS) {
                    lastProgressMs = now;
                    ws::broadcastProgress(uploadName, pct, rate, eta);
                }
                uploadPercent = (size_t)(((uint64_t)up.totalSize * 100ULL) / requestSize);		// Calculate an almost accurate percentage
#ifdef LCD_DISPLAY
                lcd::state.uploadPct = uploadPercent;									// and store in LCD state structure for progress display
        				lcd::state.uploadProgress = up.totalSize;
                if ((now - lcd::state.lastUploadEndMs) > 200) {
//                if ((now - lcd::state.lastUploadEndMs) > 400) {
                	lcd::state.lastUploadEndMs = now;
                	lcd::renderNow();
                }
#endif
//DEBUG	log("[web-dbg] %u: %u%% uploading %u bytes of %u",now,(unsigned)uploadPercent,(unsigned)uploadBytes, (unsigned)requestSize);
            }
        }

    } else if (up.status == UPLOAD_FILE_END) {
        if (uploadFile) uploadFile.close();
        if (uploadHoldsLock) { storage::unlock(); uploadHoldsLock = false; }
        led::setActivity(false);
        if (uploadError.isEmpty()) {
            uploadPercent = 100;										// Upload is complete but may round down to 99 or up to 100 so force to 100
#ifdef LCD_DISPLAY
				    lcd::state.sdUsedGB  = storage::usedBytes()  / (1024.0f * 1024.0f * 1024.0f);
            lcd::state.uploadPct = 100;							// and store in LCD state structure for progress display
        		lcd::state.isUploading = false;
		        lcd::state.uploadSuccess = true;
        		lcd::state.lastUploadEndMs = millis();	// timestamp file completion for SAVED display timeout
        		lcd::renderNow();
#endif
//DEBUG	log("[web-dbg] %3u%% uploading %u bytes of %u",(unsigned)uploadPercent,(unsigned)uploadBytes, (unsigned)requestSize);
            const uint32_t elapsed = millis() - uploadStartMs;
            const uint32_t rate = elapsed ? (uint32_t)((uint64_t)uploadBytes * 1000ULL / elapsed) : 0;
            log("[web] uploaded %s (%u bytes in %u ms, %u KB/s)", uploadName.c_str(),
                (unsigned)uploadBytes, (unsigned)elapsed, (unsigned)(rate / 1024));
            ws::broadcastProgress(uploadName, 100, rate, 0);
        }

    } else if (up.status == UPLOAD_FILE_ABORTED) {
        if (uploadFile) uploadFile.close();
        // Do not leave a truncated file that looks like a valid print job.
        if (!uploadName.isEmpty() && SD_FS.exists(uploadName)) SD_FS.remove(uploadName);
        if (uploadHoldsLock) { storage::unlock(); uploadHoldsLock = false; }
        led::setActivity(false);
        uploadError = "Upload aborted";
 				log("[web] Aborted %s after %u bytes", uploadName.c_str(), (unsigned)uploadBytes);

#ifdef LCD_DISPLAY
        lcd::state.isUploading = false;
        lcd::state.uploadSuccess = false;
        lcd::state.lastUploadEndMs = millis();	// timestamp file completion for ending display timeout
        lcd::renderNow();
#endif
    }
}

void handleUploadDone() {
    // Avoid sending a second HTTP response if rejectOversizedUpload() already sent 413
    if (!server.client().connected() && !uploadError.isEmpty()) return;
    if (auth::isRequired() && !auth::checkBasicAuth(server.header("Authorization"))) {
        if (uploadHoldsLock) { storage::unlock(); uploadHoldsLock=false; }
        if (uploadFile) { uploadFile.close(); }
        server.sendHeader("WWW-Authenticate", "Basic realm=\"PrintDrop\"");
        return sendError(401, "Authentication required");
    }
    if (!uploadError.isEmpty()) return sendError(500, uploadError);
    String j = "{\"ok\":true,\"name\":\"" + jsonEscape(uploadName) + "\",";
    j += "\"size\":" + String((uint32_t)uploadBytes) + "}";
    // Upload already withdrew the media via storage::lock(true) for the
    // duration of the write and re-presented it on unlock.  Force an
    // additional 1.5 s offline pulse so hosts that missed the first
    // transition (tiny files) still re-read the FAT. This is what makes
    // the printer show the new file without manual Eject.
    // Send the JSON first so the client sees progress immediately; the
    // 1.5 s pulse still blocks the web task but the response is already out.
    sendJson(200, j);
    storage::refreshHostView();
#ifdef LCD_DISPLAY
    lcd::renderNow();
#endif
}

// --- API: Wi-Fi ------------------------------------------------------------

void handleWifiScan() {
    if (!requireAuth()) return;
    const int n = WiFi.scanNetworks();
    String j = "{\"networks\":[";
    for (int i = 0; i < n && i < 25; ++i) {
        if (i) j += ",";
        j += "{\"ssid\":\"" + jsonEscape(WiFi.SSID(i)) + "\",";
        j += "\"rssi\":" + String(WiFi.RSSI(i)) + ",";
        j += "\"secure\":" + String(WiFi.encryptionType(i) != WIFI_AUTH_OPEN ? "true" : "false") + "}";
    }
    j += "]}";
    WiFi.scanDelete();
    sendJson(200, j);
}

void handleWifiSave() {
    if (!requireAuth()) return;
    net::Config c = net::config();
    if (server.hasArg("ssid"))     c.ssid      = server.arg("ssid");
    if (server.hasArg("password")) c.password  = server.arg("password");
    if (server.hasArg("hostname")) {
        String raw = server.arg("hostname");
        raw.trim();
        if (!raw.isEmpty()) {
            String norm = net::normalizeHostname(raw);
            if (!net::isValidHostname(norm)) {
                return sendError(400, "Invalid hostname (a-z, 0-9, hyphen, 1-63 chars, not starting/ending with -)");
            }
            String cur = net::hostname();
            cur.toLowerCase();
            String lowNorm = norm;
            lowNorm.toLowerCase();
            if (lowNorm != cur && net::isHostnameTaken(norm, 1200)) {
                String free = net::findFreeHostname(norm);
                return sendError(409, "Hostname '" + norm + "' already taken, try '" + free + "'");
            }
            c.hostname = norm;
        }
    }
    if (server.hasArg("useStatic"))c.useStatic = server.arg("useStatic") == "true" ||
                                                 server.arg("useStatic") == "1";
    if (server.hasArg("ip"))       c.ip      = server.arg("ip");
    if (server.hasArg("gw"))       c.gateway = server.arg("gw");
    if (server.hasArg("mask"))     c.mask    = server.arg("mask");
    if (server.hasArg("dns"))      c.dns     = server.arg("dns");

    if (c.ssid.isEmpty()) return sendError(400, "SSID is required");
    if (!net::saveConfig(c)) return sendError(500, "Could not save settings");

    sendJson(200, "{\"ok\":true,\"rebooting\":true}");
    wantReboot = true;
}

// --- API: Time & NTP -------------------------------------------------------

void handleTimeSave() {
    if (!requireAuth()) return;
    String srv1 = server.hasArg("srv1") ? server.arg("srv1") : net::ntpServer1;
    String srv2 = server.hasArg("srv2") ? server.arg("srv2") : net::ntpServer2;
    String tz   = server.hasArg("tz")   ? server.arg("tz")   : net::tzInfo;

    srv1.trim();
    srv2.trim();
    tz.trim();

    if (srv1.isEmpty()) return sendError(400, "Primary NTP server is required");
    if (!net::saveTimeConfig(tz, srv1, srv2)) {
        return sendError(500, "Could not save time settings");
    }

    log("[time] updated NTP (%s, %s) and TZ (%s), rebooting", srv1.c_str(), srv2.c_str(), tz.c_str());
    sendJson(200, "{\"ok\":true,\"rebooting\":true}");
    wantReboot = true;
}

void handleTimeReset() {
    if (!requireAuth()) return;
    net::resetTimeConfig();
    log("[time] reset time settings to defaults, rebooting");
    sendJson(200, "{\"ok\":true,\"rebooting\":true}");
    wantReboot = true;
}


// --- API: auth -------------------------------------------------------------

void handleAuthStatus() {
    String j = "{";
    j += "\"required\":" + String(auth::isRequired() ? "true" : "false") + ",";
    j += "\"user\":\"" + jsonEscape(auth::currentUser()) + "\"";
    j += "}";
    sendJson(200, j);
}

void handleAuthSet() {
    if (!requireAuth()) return;
    String user = server.arg("user");
    String pass = server.arg("pass");
    if (user.isEmpty() || pass.isEmpty()) return sendError(400, "user and pass required");
    if (pass.length() < 4) return sendError(400, "password too short (min 4)");
    if (!auth::setCredentials(user, pass)) return sendError(500, "NVS error");
    log("[auth] credentials changed for '%s'", user.c_str());
    sendOk();
}

// --- API: OTA --------------------------------------------------------------

String otaError;
#if 0					//FIXME: author defined but didn't use
bool   otaHoldsLock = false;
#endif

void handleOtaStatus() {
    if (!requireAuth()) return;
    String ver, notes;
    bool sdAvail = ota::checkSD(&ver, &notes);
    String j = "{";
    j += "\"current\":\"" + jsonEscape(ota::currentVersion()) + "\",";
    j += "\"sdAvailable\":" + String(sdAvail ? "true" : "false") + ",";
    if (sdAvail) {
        j += "\"sdVersion\":\"" + jsonEscape(ver) + "\",";
        j += "\"sdNotes\":\"" + jsonEscape(notes) + "\",";
    }
    j += "\"updating\":" + String(ota::isUpdating() ? "true" : "false");
    j += "}";
    sendJson(200, j);
}

void handleOtaSDTrigger() {
    if (!requireAuth()) return;
    String err;
    if (!ota::checkSD()) return sendError(404, "No SD OTA image");
    if (!ota::triggerSDUpdate(&err)) return sendError(500, err);
    sendJson(200, "{\"ok\":true,\"rebooting\":true}");
    wantReboot = true;
}

void handleOtaUploadDone() {
    if (!requireAuth()) { ota::abortUpdate(); return; }
    if (!otaError.isEmpty()) { String e=otaError; otaError=""; sendError(500, e); return; }
    String err;
    if (!ota::endUpdate(&err)) return sendError(500, err);
    log("[ota] HTTP OTA complete, rebooting");
    sendJson(200, "{\"ok\":true,\"rebooting\":true}");
    wantReboot = true;
}

void handleOtaUploadData() {
    HTTPUpload& up = server.upload();
    if (up.status == UPLOAD_FILE_START) {
        otaError = "";
        // Check credentials here, not only in handleOtaUploadDone: the data
        // callbacks run first, so an unauthenticated POST would otherwise write
        // a whole image into the OTA partition before being turned away.
        if (auth::isRequired() && !auth::checkBasicAuth(server.header("Authorization"))) {
            otaError = "Authentication required";
            return;
        }
        String err;
        size_t total = server.header("Content-Length").toInt();
        // WebServer doesn't give total easily; use UPDATE_SIZE_UNKNOWN if 0
        if (total == 0) total = UPDATE_SIZE_UNKNOWN;
        if (!ota::beginUpdate(total, &err)) { otaError = err; return; }
    } else if (up.status == UPLOAD_FILE_WRITE) {
        if (!otaError.isEmpty()) return;
        String err;
        if (!ota::writeUpdate(up.buf, up.currentSize, &err)) { otaError = err; ota::abortUpdate(); }
    } else if (up.status == UPLOAD_FILE_END) {
        // handled in done
    } else if (up.status == UPLOAD_FILE_ABORTED) {
        ota::abortUpdate();
        otaError = "Upload aborted";
#ifdef LCD_DISPLAY
        lcd::state.isUploading = false;
        lcd::state.uploadPct   = 0;
        lcd::renderNow();
#endif
    }
}

}  // namespace

bool begin() {
    auth::begin();
    ota::begin();
    ws::begin();
    if (!LittleFS.begin(false)) {
    		led::setError(true);
        log("[web] LittleFS mount failed — run 'pio run -t uploadfs'");
        // Still serve the API so the device is configurable without a UI.
    }

#if 1
    const char* hdrKeys[] = {"Authorization", "Origin", "Content-Length"};
    server.collectHeaders(hdrKeys, 3);
#else
    const char* hdrKeys[] = {"Authorization", "Origin"};
    server.collectHeaders(hdrKeys, 2);
#endif

    server.on("/api/status",    HTTP_GET,  handleStatus);
    server.on("/api/list",      HTTP_GET,  handleList);
    server.on("/api/download",  HTTP_GET,  handleDownload);
    server.on("/api/delete",    HTTP_POST, handleDelete);
    server.on("/api/mkdir",     HTTP_POST, handleMkdir);
    server.on("/api/rename",    HTTP_POST, handleRename);
    server.on("/api/eject",     HTTP_POST, handleEject);
    server.on("/api/usb/reattach", HTTP_POST, handleReattach);
    server.on("/api/wifi/scan", HTTP_GET,  handleWifiScan);
    server.on("/api/wifi",      HTTP_POST, handleWifiSave);
    server.on("/api/time",       HTTP_POST, handleTimeSave);
    server.on("/api/time/reset", HTTP_POST, handleTimeReset);
    server.on("/api/upload",    HTTP_POST, handleUploadDone, handleUploadData);
    server.on("/api/auth/status", HTTP_GET,  handleAuthStatus);
    server.on("/api/auth/set",    HTTP_POST, handleAuthSet);
    server.on("/api/ota/status",  HTTP_GET,  handleOtaStatus);
    server.on("/api/ota/sd",      HTTP_POST, handleOtaSDTrigger);
    server.on("/api/ota",         HTTP_POST, handleOtaUploadDone, handleOtaUploadData);
#ifdef LCD_DISPLAY
    server.on("/api/lcd",         HTTP_POST, handleLcdSave);
    server.on("/api/lcd/reset",   HTTP_POST, handleLcdReset);
#endif

    server.onNotFound(handleNotFound);
    server.begin();
    log("[web] listening on port 80, ws on 81, auth %s", auth::isRequired() ? "on" : "off");
    return true;
}

void loop() {
    server.handleClient();
    ws::loop();
    ota::loop();
}
bool rebootRequested() { return wantReboot; }

}  // namespace web
