#pragma once
#include <Arduino.h>

// LCD display routines
namespace lcd {

#ifdef LCD_DISPLAY
struct PortalState {
    // WiFi AP Status
    String ssid = "<Uninitialized>";
    String ip   = "xxx.xxx.xxx.xxx";
    uint8_t clientCount = 0;

    // SD Card Metrics
    bool sdMounted      = false;
    float sdUsedGB      = 0.0f;
    float sdTotalGB     = 0.0f;
    uint32_t fileCount  = 0;

    // Live Upload Telemetry
    bool isUploading    = false;
    bool uploadSuccess  = false;
    String uploadFile   = "";
    uint8_t uploadPct   = 0;						// 0 - 100
    size_t uploadSize		= 0;						// Approximate total size of upload file (includes http headers so always a bit high)
    size_t uploadProgress = 0;					// Cumulative bytes transferred for this upload
    unsigned long lastUploadEndMs = 0;	// Used to space out renderNow() updates
    
    // LCD configuration - these get initialized elsewhere
    uint8_t lcdOrient = 0;
    String lcdOrientTxt[4];
};

// Shared state accessible by WiFi, SD, and WebServer modules
extern PortalState state;

void renderNow(); // Call directly during active uploads for smooth progress updates
bool saveLCDconfig(uint8_t lcdOrient, const String& lcdOrientTxt0, const String& lcdOrientTxt1, const String& lcdOrientTxt2, const String& lcdOrientTxt3);
void resetLCDconfig();
#endif

void begin();
void loop();

}  // namespace lcd
