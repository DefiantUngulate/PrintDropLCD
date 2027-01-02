#include "net.h"

#include <WiFi.h>
#include <ESPmDNS.h>
#include <WiFiUdp.h>
#include <Preferences.h>
#include <ImprovWiFiBLE.h>
#include <NimBLEDevice.h>

#include "config.h"
#include "time.h"
#include "esp_sntp.h"

#ifdef LCD_DISPLAY
#include "lcd.h"
#endif

namespace net {

// Strings to hold timezone and NTP server info
String tzInfo;
String ntpServer1;
String ntpServer2;

namespace {

Preferences prefs;
Config      active;
bool        apMode = false;

ImprovWiFiBLE* improvBle = nullptr;
bool           improvReboot  = false;
uint32_t       improvRebootAt = 0;

const char* kNamespace = "printdrop";

void log(const char* fmt, ...) {
    char buf[192];
    va_list args;
    va_start(args, fmt);
    vsnprintf(buf, sizeof(buf), fmt, args);
    va_end(args);
    Serial.println(buf);
}

// Works like prefs.getString *BUT* if the key does not exist, creates it and stores the default
String getOrInitString(const char* key, const String defaultValue = "") {
  if (prefs.isKey(key)) {
    return prefs.getString(key, defaultValue);
  }
  
  prefs.putString(key, defaultValue);
  Serial.printf("[net] NVS key '%s' initialized to: '%s'\n", key, defaultValue.c_str());
  return defaultValue;
}


Config load() {
    Config c;
    // Opened read-write: a read-only open of a namespace that does not exist
    // yet logs an nvs_open NOT_FOUND error on every first boot. Opening for
    // write creates it silently; nothing is written unless saveConfig runs.
    prefs.begin(kNamespace, false);
    c.ssid      = prefs.getString("ssid", "");
    c.password  = prefs.getString("pass", "");
    c.hostname  = prefs.getString("host", DEFAULT_HOSTNAME);
    c.useStatic = prefs.getBool("static", false);
    c.ip        = prefs.getString("ip", "");
    c.gateway   = prefs.getString("gw", "");
    c.mask      = prefs.getString("mask", "255.255.255.0");
    c.dns       = prefs.getString("dns", "");
		// Need to guard against changing the ntpServer hostnames if SNTP is already running
		if (esp_sntp_enabled()) {
			esp_sntp_stop();
		}
		// Get NTP/TZ information from NVS, storing the defaults if not existing already
		tzInfo			= getOrInitString("tzInfo",DEFAULT_TZINFO);	
		ntpServer1	= getOrInitString("ntpServer1","pool.ntp.org");
		ntpServer2	= getOrInitString("ntpServer2","time.nist.gov");
    prefs.end();
    if (c.hostname.isEmpty()) c.hostname = DEFAULT_HOSTNAME;
    return c;
}

void syncTime() {
  // Sets timezone + starts background NTP sync (defaults to ~1 hour refresh)
  log("[net] SNTP starting with NTP servers %s and %s and tzInfo=\"%s\"", ntpServer1.c_str(), ntpServer2.c_str(), tzInfo.c_str());
  configTzTime(tzInfo.c_str(), ntpServer1.c_str(), ntpServer2.c_str());

  struct tm timeinfo;
  Serial.print("[net] Waiting for NTP sync");
  // Wait up to ~10 seconds for the first valid timestamp
  while (!getLocalTime(&timeinfo, 10000)) {
    Serial.print(".");
    delay(500);
  }
  Serial.print("\n[net] Time synced: ");
  Serial.print(&timeinfo, "%Y-%m-%d %H:%M:%S (%Z)	");
  Serial.println(tzInfo);
}

void onImprovConnected(const char* ssid, const char* password) {
    log("[net] Improv BLE provisioned SSID \"%s\"", ssid);
    Config c = active;
    c.ssid      = ssid;
    c.password  = password;
    c.useStatic = false;
    if (saveConfig(c)) {
        // Schedule reboot in loop() so Improv finishes sending the redirect URL over BLE
        improvReboot   = true;
        improvRebootAt = millis() + 1500;
    }
}

void startImprovBle() {
    if (improvBle != nullptr) return;

    improvBle = new ImprovWiFiBLE();
    String redirectUrl = "http://" + active.hostname + ".local/";

    improvBle->onImprovConnected(onImprovConnected);
    improvBle->setDeviceInfo(
        ImprovTypes::ChipFamily::CF_ESP32_S3,
        PRINTDROP_NAME,
        PRINTDROP_VERSION,
        active.hostname.c_str(),
        redirectUrl.c_str()
    );
    log("[net] Improv Wi-Fi BLE advertising started");
}


void startAccessPoint() {
    apMode = true;
    // WIFI_AP_STA allows Improv BLE to test STA connections while keeping the SoftAP alive
    WiFi.mode(WIFI_AP_STA);
    WiFi.softAP(AP_SSID_PREFIX, AP_PASSWORD);
    log("[net] access point \"%s\" up at %s",
        AP_SSID_PREFIX, WiFi.softAPIP().toString().c_str());
    log("[net] password: %s", AP_PASSWORD);

    startImprovBle();
}

bool applyStaticIp(const Config& c) {
    IPAddress ip, gw, mask, dns;
    if (!ip.fromString(c.ip) || !gw.fromString(c.gateway) || !mask.fromString(c.mask)) {
        log("[net] static IP settings are malformed, using DHCP");
        return false;
    }
    if (!c.dns.isEmpty() && dns.fromString(c.dns)) {
        return WiFi.config(ip, gw, mask, dns);
    }
    return WiFi.config(ip, gw, mask);
}

void startMdns(const String& host) {
#if PRINTDROP_ENABLE_MDNS
    if (!MDNS.begin(host.c_str())) {
        log("[net] mDNS failed to start");
    } else {
        MDNS.addService("http", "tcp", 80);
        MDNS.addServiceTxt("http", "tcp", "path", "/");
        log("[net] mDNS: http://%s.local", host.c_str());
    }
#else
    (void)host;
#endif
}

#if PRINTDROP_ENABLE_LLMNR
WiFiUDP llmnrUdp;
bool    llmnrRunning = false;

void startLlmnr(const String& host) {
    // LLMNR answers single-label names (http://printdrop) on Windows without
    // Bonjour. Minimal UDP responder on 5355, unicast answer.
    if (llmnrRunning) { llmnrUdp.stop(); llmnrRunning = false; }
    if (host.isEmpty()) return;
    if (!llmnrUdp.beginMulticast(IPAddress(224,0,0,252), 5355)) {
        // Fallback unicast
        if (!llmnrUdp.begin(5355)) {
            log("[net] LLMNR: failed to bind 5355");
            return;
        }
    }
    llmnrRunning = true;
    log("[net] LLMNR: http://%s (single-label)", host.c_str());
}

void pollLlmnr(const String& host) {
    if (!llmnrRunning) return;
    int sz = llmnrUdp.parsePacket();
    if (sz <= 0) return;
    uint8_t buf[512];
    int len = llmnrUdp.read(buf, sizeof(buf));
    if (len < 12) return;
    // DNS header: ID 2, flags 2, QDCOUNT 2, AN 2, NS 2, AR 2
    uint16_t qd = (buf[4] << 8) | buf[5];
    if (qd == 0) return;
    // Parse QNAME
    int pos = 12;
    String qname;
    while (pos < len && buf[pos] != 0) {
        uint8_t l = buf[pos++];
        if (pos + l > len) return;
        if (!qname.isEmpty()) qname += ".";
        for (uint8_t i=0;i<l;++i) qname += (char)tolower(buf[pos+i]);
        pos += l;
    }
    if (pos >= len) return;
    pos++; // null
    if (pos + 4 > len) return;
    uint16_t qtype = (buf[pos]<<8)|buf[pos+1];
    uint16_t qclass = (buf[pos+2]<<8)|buf[pos+3];
    // Only A / ANY
    if (qtype != 1 && qtype != 255) return;
    if (qclass != 1 && qclass != 255) return;
    String hostL = host; hostL.toLowerCase();
    String hostLocal = hostL + ".local";
    qname.toLowerCase();
    if (qname != hostL && qname != hostLocal) return;
    // Build response: copy header, set QR=1, AA=1, copy question, add answer
    uint8_t resp[512];
    memcpy(resp, buf, len);
    resp[2] |= 0x80; // QR
    resp[2] |= 0x04; // AA
    resp[3] &= ~0x0F; // RCODE 0
    // ANCOUNT = 1
    resp[6]=0; resp[7]=1;
    int rpos = len;
    // Answer: pointer to QNAME (0xC0 0x0C), type A, class IN, TTL 30, RDLEN 4, RDATA IP
    if (rpos + 16 > (int)sizeof(resp)) return;
    resp[rpos++]=0xC0; resp[rpos++]=0x0C;
    resp[rpos++]=0x00; resp[rpos++]=0x01; // A
    resp[rpos++]=0x00; resp[rpos++]=0x01; // IN
    resp[rpos++]=0x00; resp[rpos++]=0x00; resp[rpos++]=0x00; resp[rpos++]=0x1E; // 30s
    resp[rpos++]=0x00; resp[rpos++]=0x04;
    IPAddress ip = WiFi.localIP();
    if (ip == IPAddress(0,0,0,0)) ip = WiFi.softAPIP();
    resp[rpos++]=ip[0]; resp[rpos++]=ip[1]; resp[rpos++]=ip[2]; resp[rpos++]=ip[3];
    llmnrUdp.beginPacket(llmnrUdp.remoteIP(), llmnrUdp.remotePort());
    llmnrUdp.write(resp, rpos);
    llmnrUdp.endPacket();
}
#else
void startLlmnr(const String&) {}
void pollLlmnr(const String&) {}
#endif

}  // namespace

bool isValidHostname(const String& name) {
    if (name.length() < 1 || name.length() > 63) return false;
    if (name.startsWith("-") || name.endsWith("-")) return false;
    for (size_t i = 0; i < name.length(); ++i) {
        char c = name[i];
        if (!((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '-' || (c >= 'A' && c <= 'Z'))) return false;
    }
    return true;
}

String normalizeHostname(const String& raw) {
    String s = raw;
    s.trim();
    s.toLowerCase();
    String out;
    out.reserve(s.length());
    for (size_t i = 0; i < s.length(); ++i) {
        char c = s[i];
        if ((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '-') out += c;
        else if (c == '_' || c == ' ' || c == '.') out += '-';
    }
    while (out.indexOf("--") >= 0) out.replace("--", "-");
    while (out.startsWith("-")) out.remove(0, 1);
    while (out.endsWith("-")) out.remove(out.length() - 1);
    if (out.length() > 63) out = out.substring(0, 63);
    while (out.endsWith("-")) out.remove(out.length() - 1);
    if (out.isEmpty()) out = DEFAULT_HOSTNAME;
    return out;
}

bool isHostnameTaken(const String& name, uint32_t timeoutMs) {
#if PRINTDROP_ENABLE_MDNS
    if (name.isEmpty()) return false;
    if (WiFi.status() != WL_CONNECTED) return false;
    String n = name;
    n.toLowerCase();
    IPAddress ip = MDNS.queryHost(n.c_str(), timeoutMs);
    if (ip != IPAddress(0,0,0,0)) {
        IPAddress self = WiFi.localIP();
        if (ip == self) return false;
        Serial.printf("[net] hostname '%s.local' already at %s\n", n.c_str(), ip.toString().c_str());
        return true;
    }
#else
    (void)timeoutMs;
#endif
    return false;
}

String findFreeHostname(const String& base) {
    String b = normalizeHostname(base);
    if (!isHostnameTaken(b)) return b;
    for (int i = 2; i <= 10; ++i) {
        String cand = b + "-" + String(i);
        if (!isHostnameTaken(cand)) return cand;
    }
    String cand = b + "-" + String((uint32_t)ESP.getEfuseMac() & 0xFFF, HEX);
    cand.toLowerCase();
    return cand;
}

bool begin() {
    active = load();

    WiFi.persistent(false);
    WiFi.setHostname(active.hostname.c_str());

    if (active.ssid.isEmpty()) {
        log("[net] no network configured");
        startAccessPoint();
//XXX        startMdns(active.hostname);		// Should NOT start mDNS in AP mode, causes BLE conflicts
        startLlmnr(active.hostname);
#ifdef LCD_DISPLAY
    		// Update LCD telemetry state directly
    		//lcd::state.ssid = hostname().c_str();
    		lcd::state.ssid = currentSsid().c_str();
    		lcd::state.ip = localIp().toString().c_str();
    		lcd::renderNow();
#endif
        return false;
    }

    WiFi.mode(WIFI_STA);
    if (active.useStatic) applyStaticIp(active);
    WiFi.setHostname(active.hostname.c_str());
    WiFi.begin(active.ssid.c_str(), active.password.c_str());
    log("[net] joining \"%s\"...", active.ssid.c_str());

    const uint32_t deadline = millis() + WIFI_CONNECT_TIMEOUT_MS;
    while (WiFi.status() != WL_CONNECTED && millis() < deadline) {
        delay(250);
    }

    if (WiFi.status() != WL_CONNECTED) {
        log("[net] could not join \"%s\"", active.ssid.c_str());
        WiFi.disconnect(true);
        startAccessPoint();
//XXX        startMdns(active.hostname);		// Should NOT start mDNS in AP mode, causes BLE conflicts
        startLlmnr(active.hostname);
#ifdef LCD_DISPLAY
    		// Update LCD telemetry state directly
    		lcd::state.ssid = currentSsid().c_str();
    		lcd::state.ip = localIp().toString().c_str();
    		lcd::renderNow();
#endif
        return false;
    }

    apMode = false;
    // Reconnect automatically if the office AP drops.
    WiFi.setAutoReconnect(true);
    log("[net] joined \"%s\" as %s (%d dBm)",
        active.ssid.c_str(), WiFi.localIP().toString().c_str(), (int)WiFi.RSSI());
    // If another PrintDrop already claims this name, use a free variant for this session.
    // mDNS probing is blocking (~1.5s) but happens only once at boot.
    {
        String free = findFreeHostname(active.hostname);
        if (free != active.hostname) {
            log("[net] hostname '%s' is taken, using '%s' for this session — set a unique hostname to make it permanent", active.hostname.c_str(), free.c_str());
            active.hostname = free;
        }
    }
    syncTime();										// Start NTP service to set the realtime clock (RTC)
    startMdns(active.hostname);
    startLlmnr(active.hostname);
#ifdef LCD_DISPLAY
    // Update LCD telemetry state directly
    lcd::state.ssid = active.hostname.c_str();
    lcd::state.ip = localIp().toString().c_str();
 		lcd::renderNow();
#endif
    log("[net] also at http://%s/ and http://%s.local/ (mDNS+LLMNR)", active.hostname.c_str(), active.hostname.c_str());
    return true;
}

void loop() {
    pollLlmnr(active.hostname);
    if (improvReboot && (int32_t)(millis() - improvRebootAt) >= 0) {
        log("[net] rebooting to apply Improv Wi-Fi settings...");
        NimBLEDevice::deinit(true);
        ESP.restart();
    }
}

bool      isAccessPoint() { return apMode; }
String    currentSsid()   { return apMode ? String(AP_SSID_PREFIX) : active.ssid; }
String    hostname()      { return active.hostname; }
IPAddress localIp()       { return apMode ? WiFi.softAPIP() : WiFi.localIP(); }
int32_t   rssi()          { return apMode ? 0 : WiFi.RSSI(); }
Config    config()        { return active; }

bool saveConfig(const Config& cfg) {
    if (!prefs.begin(kNamespace, false)) return false;
    prefs.putString("ssid", cfg.ssid);
    prefs.putString("pass", cfg.password);
    prefs.putString("host", cfg.hostname.isEmpty() ? String(DEFAULT_HOSTNAME) : cfg.hostname);
    prefs.putBool("static", cfg.useStatic);
    prefs.putString("ip",   cfg.ip);
    prefs.putString("gw",   cfg.gateway);
    prefs.putString("mask", cfg.mask.isEmpty() ? String("255.255.255.0") : cfg.mask);
    prefs.putString("dns",  cfg.dns);
    prefs.end();
    log("[net] configuration saved for \"%s\"", cfg.ssid.c_str());
    return true;
}
bool saveTimeConfig(const String& tz, const String& server1, const String& server2) {
    if (!prefs.begin(kNamespace, false)) return false;
    tzInfo     = tz;
    ntpServer1 = server1;
    ntpServer2 = server2;
    prefs.putString("tzInfo", tzInfo);
    prefs.putString("ntpServer1", ntpServer1);
    prefs.putString("ntpServer2", ntpServer2);
    prefs.end();
    log("[net] time config saved: tz=\"%s\", ntp1=\"%s\", ntp2=\"%s\"",
        tzInfo.c_str(), ntpServer1.c_str(), ntpServer2.c_str());

    if (!apMode && WiFi.status() == WL_CONNECTED) {
        if (esp_sntp_enabled()) {
            esp_sntp_stop();
        }
        syncTime();
    }
    return true;
}

void resetTimeConfig() {
    if (!prefs.begin(kNamespace, false)) return;
    prefs.remove("tzInfo");
    prefs.remove("ntpServer1");
    prefs.remove("ntpServer2");
    prefs.end();
    log("[net] time config cleared");
}



}  // namespace net
