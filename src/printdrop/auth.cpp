#include "auth.h"
#include <Preferences.h>
#include <esp_idf_version.h>
#include "config.h"

#if ESP_IDF_VERSION_MAJOR >= 6
#include <psa/crypto.h>
#else
#include <mbedtls/sha256.h>
#endif

namespace auth {
namespace {

Preferences prefs;
String      cachedUser;
String      cachedHash;
bool        required = true;

String toHex(const uint8_t* d, size_t n) {
    char out[65];
    for (size_t i = 0; i < n; ++i) sprintf(out + i * 2, "%02x", d[i]);
    out[n * 2] = 0;
    return String(out);
}

// Self-contained RFC 4648 Base64 decoder (works identically on 8.x and 9.x)
bool decodeBase64(const String& in, String& out) {
    static const int8_t kTable[256] = {
        -1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,
        -1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,
        -1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,62,-1,-1,-1,63,
        52,53,54,55,56,57,58,59,60,61,-1,-1,-1,-2,-1,-1,
        -1, 0, 1, 2, 3, 4, 5, 6, 7, 8, 9,10,11,12,13,14,
        15,16,17,18,19,20,21,22,23,24,25,-1,-1,-1,-1,-1,
        -1,26,27,28,29,30,31,32,33,34,35,36,37,38,39,40,
        41,42,43,44,45,46,47,48,49,50,51,-1,-1,-1,-1,-1,
        -1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,
        -1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,
        -1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,
        -1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,
        -1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,
        -1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,
        -1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,
        -1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1
    };

    size_t len = in.length();
    if (len == 0 || (len % 4) != 0) return false;

    out = "";
    out.reserve((len / 4) * 3);

    uint32_t buf = 0;
    int bits = 0;
    for (size_t i = 0; i < len; ++i) {
        uint8_t c = (uint8_t)in[i];
        int8_t val = kTable[c];
        if (val == -1) return false; // Invalid character
        if (val == -2) {             // '=' padding
            if (i < len - 2) return false;
            if (i == len - 2 && in[len - 1] != '=') return false;
            break;
        }
        buf = (buf << 6) | (uint8_t)val;
        bits += 6;
        if (bits >= 8) {
            bits -= 8;
            out += (char)((buf >> bits) & 0xFF);
        }
    }
    return true;
}

void load() {
    prefs.begin("printdrop", true);
    cachedUser = prefs.getString("auth_user", PRINTDROP_AUTH_USER);
    cachedHash = prefs.getString("auth_hash", PRINTDROP_AUTH_PASS_HASH);
    prefs.end();
    // If NVS was empty, seed it
    if (cachedUser.isEmpty() || cachedHash.isEmpty()) {
        cachedUser = PRINTDROP_AUTH_USER;
        cachedHash = PRINTDROP_AUTH_PASS_HASH;
        prefs.begin("printdrop", false);
        prefs.putString("auth_user", cachedUser);
        prefs.putString("auth_hash", cachedHash);
        prefs.end();
    }
#if PRINTDROP_AUTH_REQUIRED == 0
    required = false;
#else
    required = true;
#endif
    // Allow runtime override via NVS key auth_required
    prefs.begin("printdrop", true);
    if (prefs.isKey("auth_required")) required = prefs.getBool("auth_required", required);
    prefs.end();
}

}  // namespace

String sha256Hex(const String& plain) {
    uint8_t hash[32];
#if ESP_IDF_VERSION_MAJOR >= 6
    size_t hash_len = 0;
    psa_status_t status = psa_hash_compute(
        PSA_ALG_SHA_256,
        (const uint8_t*)plain.c_str(),
        plain.length(),
        hash,
        sizeof(hash),
        &hash_len
    );
    if (status != PSA_SUCCESS || hash_len != 32) {
        return String();
    }
#else
    mbedtls_sha256_context ctx;
    mbedtls_sha256_init(&ctx);
    mbedtls_sha256_starts(&ctx, 0);
    mbedtls_sha256_update(&ctx, (const uint8_t*)plain.c_str(), plain.length());
    mbedtls_sha256_finish(&ctx, hash);
    mbedtls_sha256_free(&ctx);
#endif
    return toHex(hash, 32);
}

void begin() { load(); }

bool isRequired() { return required; }

String currentUser() { return cachedUser; }

bool checkBasicAuth(const String& header) {
    if (!required) return true;
    if (header.isEmpty()) return false;
    // Header is "Basic <base64>"
    const String prefix = "Basic ";
    if (!header.startsWith(prefix)) return false;
    String b64 = header.substring(prefix.length());
    b64.trim();

    String decoded;
    if (!decodeBase64(b64, decoded)) return false;

    int colon = decoded.indexOf(':');
    if (colon < 0) return false;
    String user = decoded.substring(0, colon);
    String pass = decoded.substring(colon + 1);
    if (user != cachedUser) return false;
    String h = sha256Hex(pass);
    if (h.isEmpty()) return false;
    h.toLowerCase();
    String ch = cachedHash;
    ch.toLowerCase();
    return h == ch;
}

bool setCredentials(const String& user, const String& passPlain) {
    if (user.isEmpty() || passPlain.isEmpty()) return false;
    String h = sha256Hex(passPlain);
    if (h.isEmpty()) return false;
    h.toLowerCase();
    prefs.begin("printdrop", false);
    bool ok = prefs.putString("auth_user", user) && prefs.putString("auth_hash", h);
    prefs.end();
    if (ok) { cachedUser = user; cachedHash = h; }
    return ok;
}

bool clear() {
    prefs.begin("printdrop", false);
    bool ok = prefs.putString("auth_user", PRINTDROP_AUTH_USER) &&
              prefs.putString("auth_hash", PRINTDROP_AUTH_PASS_HASH) &&
              prefs.putBool("auth_required", PRINTDROP_AUTH_REQUIRED != 0);
    prefs.end();
    if (ok) load();
    return ok;
}

}  // namespace auth
