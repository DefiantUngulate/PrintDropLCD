#pragma once

// Wi-Fi provisioning and discovery.
//
// Credentials live in NVS, never in the source tree. With none stored, or when
// the stored network cannot be joined, the device raises its own access point
// so the setup page is always reachable.

#include <Arduino.h>
#include <IPAddress.h>

namespace net {

extern String tzInfo;
extern String ntpServer1;
extern String ntpServer2;

struct Config {
    String ssid;
    String password;
    String hostname   = "printdrop";
    bool   useStatic  = false;
    String ip, gateway, mask, dns;
};

bool begin();                 // returns true if joined a network, false if in AP mode
void loop();

bool   isAccessPoint();
String currentSsid();
String hostname();
IPAddress localIp();
int32_t rssi();

// Hostname helpers — RFC1123: 1..63 chars, a-z0-9 and hyphen, not starting/ending with hyphen.
bool isValidHostname(const String& name);
String normalizeHostname(const String& raw);
// Blocking mDNS probe (~1.5s). Returns true if another host on the LAN already
// answers for `name.local`. Only meaningful when Wi-Fi is in STA and connected.
bool isHostnameTaken(const String& name, uint32_t timeoutMs = 1500);
// Tries base, base-2 … base-10 and returns the first free name, or base-2 as
// fallback if all are taken.
String findFreeHostname(const String& base);

Config config();
// Persists to NVS. The caller is expected to reboot; the radio has to restart
// either way and a clean boot avoids half-applied static-IP state.
bool saveConfig(const Config& cfg);
bool saveTimeConfig(const String& tz, const String& server1, const String& server2);
void resetTimeConfig();

}  // namespace net
