#ifdef LCD_DISPLAY
// 
// If LCD_DISPLAY is defined, then use TFT_eSPI to control it
//
#include "config.h"
#include "lcd.h"
// Defined in platform_ini_configuration.py based on board ID, e.g. "bootlogo-lilygo-t-dongle-s3.h"
#include LCD_BOOTLOGO_H
#include <TFT_eSPI.h>
#include "net.h"

extern const uint8_t img_t_bootlogo_map[];

struct MetricStr {
    char buf[16];
    const char* c_str() const { return buf; }
};

inline MetricStr metric(double value, int decimals = 1) {
    MetricStr out;
    const char* suffixes[] = {"", "k", "M", "G", "T", "P"};
    int tier = 0;
    double scaled = value;

    while (std::abs(scaled) >= 1000.0 && tier < 5) {
        scaled /= 1000.0;
        tier++;
    }

    if (tier == 0) {
        std::snprintf(out.buf, sizeof(out.buf), "%.0f", scaled);
    } else {
        std::snprintf(out.buf, sizeof(out.buf), "%.*f%s", decimals, scaled, suffixes[tier]);
    }
    return out;
}


namespace lcd {
	
PortalState state;
static TFT_eSPI tft = TFT_eSPI();
static TFT_eSprite spr = TFT_eSprite(&tft);	

// RGB565 Palette
constexpr uint16_t COL_BG         = 0x0000; // Pure Black
constexpr uint16_t COL_TEXT_MAIN  = 0xFFFF; // Pure White
constexpr uint16_t COL_TEXT_MUTED = 0x9CD3; // Light Gray
constexpr uint16_t COL_DIVIDER    = 0x2945; // Subtle Slate Divider
constexpr uint16_t COL_PILL_ON    = 0x05E0; // Active Green
constexpr uint16_t COL_PILL_OFF   = 0x3186; // Idle Dark Gray
constexpr uint16_t COL_BAR_TRACK  = 0x18E3; // Progress Bar Background
constexpr uint16_t COL_BAR_NORM   = 0x07FF; // Cyan (SD < 80%)
constexpr uint16_t COL_BAR_WARN   = 0xFD20; // Orange (SD 80-95%)
constexpr uint16_t COL_BAR_CRIT   = 0xF800; // Red (SD > 95%)
constexpr uint16_t COL_RX_ACTIVE  = 0x07E0; // Bright Green (Upload RX)

static String truncateText(const String &str, size_t maxChars) {
    if (str.length() <= maxChars) return str;
    return str.substring(0, maxChars - 2) + "..";
}

// Return TRUE if realtime clock (RTC) has been set
bool isTimeSet() {
  struct tm timeinfo;
  return getLocalTime(&timeinfo, 0); // 0 ms timeout = instant check
}


void begin() {

  // Enable LCD backlight (try HIGH if LOW keeps the screen dark)
  pinMode(TFT_BL, OUTPUT);
  digitalWrite(TFT_BL, LOW);

  tft.init();
//  tft.setRotation(1); // Landscape (160x80), QWIIC connector down
  tft.setRotation(3); // Landscape (160x80), QWIIC connector up
  tft.fillScreen(TFT_BLACK);
  // LVGL uint8_t arrays are little-endian RGB565; swap bytes for SPI pushImage
  tft.setSwapBytes(true);

  // Cast uint8_t* to uint16_t* and draw full-screen (160x80)
  tft.pushImage(0, 0, 160, 80, (const uint16_t *)img_t_bootlogo_map);

	// Setup sprite for off-screen updates
  spr.setColorDepth(16);
  spr.createSprite(160, 80);
  spr.setSwapBytes(true);

}

void renderNow() {

//DEBUG	Serial.printf("[lcd] renderNow() Zone 1: isUploading=%u %u%% %u %u\n",state.isUploading,(unsigned)state.uploadPct,state.lastUploadEndMs,millis());
    spr.fillSprite(COL_BG);

    // =========================================================================
    // ZONE 1: NETWORK & CLIENT PILL (y = 0..38)
    // =========================================================================
    spr.setTextFont(2);
    spr.setTextDatum(TL_DATUM);

    // 1. Full-width SSID on Row 1 (now fits up to 19 chars without clipping)
    if (net::isAccessPoint()) {
	    spr.setTextColor(COL_BAR_NORM, COL_BG);
	    spr.drawString(truncateText(state.ssid, 19), 4, 2);
    } else {
	    char urlBuf[64];
    	snprintf(urlBuf, sizeof(urlBuf), "http://%s", state.ssid.c_str());
	    spr.setTextColor(COL_TEXT_MAIN, COL_BG);
	    spr.drawString(truncateText(urlBuf, 19), 4, 2);
    }

    // 2. IP Address on Row 2 (y = 20)
    spr.setTextColor(COL_TEXT_MUTED, COL_BG);
    spr.drawString("IP:", 4, 20);
    spr.setTextColor(COL_TEXT_MAIN, COL_BG);
    spr.drawString(state.ip, 26, 20);

    // 3. Client Count Pill aligned with IP row (x = 116..156, y = 21..35)
    uint16_t pillColor = (state.clientCount > 0) ? COL_PILL_ON : COL_PILL_OFF;
    spr.fillRoundRect(142, 21, 14, 15, 3, pillColor);

    spr.setTextFont(1);
    spr.setTextDatum(MC_DATUM);
    spr.setTextColor(COL_TEXT_MAIN, pillColor);
    char cliBuf[10];
    snprintf(cliBuf, sizeof(cliBuf), "%u", state.clientCount);
    spr.drawString(cliBuf, 150, 29);

    spr.drawFastHLine(4, 39, 152, COL_DIVIDER);

    // =========================================================================
    // ZONE 2: STORAGE OR LIVE UPLOAD PROGRESS BAR (y = 40..66)
    // =========================================================================
    spr.setTextFont(1);

    if (!state.sdMounted) {
        spr.setTextDatum(MC_DATUM);
        spr.setTextColor(COL_BAR_CRIT, COL_BG);
        spr.drawString("! NO SD CARD DETECTED !", 80, 53);
    } else {
        uint8_t barPct = 0;
        uint16_t barColor = COL_BAR_NORM;

        if (state.isUploading) {
//DEBUG	Serial.printf("[lcd] renderNow() Zone 2: isUploading=%u %u%% %u %u\n",state.isUploading,(unsigned)state.uploadPct,state.lastUploadEndMs,millis());
            barPct = constrain(state.uploadPct, 0, 100);
            barColor = COL_RX_ACTIVE;

            spr.setTextDatum(TL_DATUM);
            spr.setTextColor(COL_RX_ACTIVE, COL_BG);
            spr.drawString("UPLOADING...", 4, 43);

            spr.setTextDatum(TR_DATUM);
            spr.setTextColor(COL_TEXT_MAIN, COL_BG);
            char ratioStr[32];
            snprintf(ratioStr, sizeof(ratioStr), "%s/%s", metric(state.uploadProgress).c_str(),metric(state.uploadSize).c_str());
            spr.drawString(ratioStr, 156, 43);
        } else {
            if (state.sdTotalGB > 0.01f) {
                barPct = constrain((uint8_t)((state.sdUsedGB / state.sdTotalGB) * 100.0f), 0, 100);
            }
            if (barPct > 95)      barColor = COL_BAR_CRIT;
            else if (barPct > 80) barColor = COL_BAR_WARN;

            spr.setTextDatum(TL_DATUM);
            spr.setTextColor(COL_TEXT_MAIN, COL_BG);
            char sdBuf[20];
            snprintf(sdBuf, sizeof(sdBuf), "SD %.1f/%.1fG", state.sdUsedGB, state.sdTotalGB);
            spr.drawString(sdBuf, 4, 43);

            // SD Mode Pill aligned to the right edge (x = 156), SPI and SDIO 1-bit will be subdued, SDIO 4-bit will be green 
#ifdef USE_SDIO
            uint16_t modePillColor = (SDMMC_WIDTH > 1) ? COL_PILL_ON : COL_PILL_OFF;
            constexpr char modePillText[] = "SDIO";
#else
            uint16_t modePillColor = COL_PILL_OFF;
						constexpr char modePillText[] = "SPI";
#endif
            int modePillW = spr.textWidth(modePillText) + 6;
            int modePillH = 11;
            int modePillX = 156 - modePillW;
            int modePillY = 41;

            spr.fillRoundRect(modePillX, modePillY, modePillW, modePillH, 3, modePillColor);
            spr.setTextDatum(MC_DATUM);
            spr.setTextColor(COL_TEXT_MAIN, modePillColor);
            spr.drawString(modePillText, modePillX + ((modePillW + 1) / 2), modePillY + ((modePillH + 1) / 2));
        }

        const int barX = 4;
        const int barY = 55;
        const int barW = 122;
        const int barH = 9;

        spr.fillRect(barX, barY, barW, barH, COL_BAR_TRACK);
        spr.drawRect(barX, barY, barW, barH, COL_DIVIDER);

        int fillW = ((barW - 2) * barPct) / 100;
        if (fillW > 0) {
            spr.fillRect(barX + 1, barY + 1, fillW, barH - 2, barColor);
        }

        spr.setTextDatum(TL_DATUM);
        spr.setTextColor(COL_TEXT_MAIN, COL_BG);
        char rightPct[6];
        snprintf(rightPct, sizeof(rightPct), "%u%%", barPct);
        spr.drawString(rightPct, 131, 56);
    }

    spr.drawFastHLine(4, 67, 152, COL_DIVIDER);

    // =========================================================================
    // ZONE 3: STATUS TICKER FOOTER (y = 68..79)
    // =========================================================================
    spr.setTextFont(1);
    spr.setTextDatum(TL_DATUM);

//DEBUG	Serial.printf("[lcd] renderNow() Zone 3: isUploading=%u %u%% %u %u\n",state.isUploading,(unsigned)state.uploadPct,state.lastUploadEndMs,millis());

    if (state.isUploading) {
        spr.setTextColor(COL_RX_ACTIVE, COL_BG);
        String rxLine = "^ RX: " + truncateText(state.uploadFile, 19);
        spr.drawString(rxLine, 4, 70);
    } else if (state.lastUploadEndMs > 0 && (millis() - state.lastUploadEndMs < 1500)) {
    		if (state.uploadSuccess) {
    			spr.setTextColor(COL_PILL_ON, COL_BG);
        	String doneLine = "+ SAVED: " + truncateText(state.uploadFile, 16);
	        spr.drawString(doneLine, 4, 70);
        } else {
    			spr.setTextColor(COL_BAR_CRIT, COL_BG);
        	String failedLine = "+FAILED: " + truncateText(state.uploadFile, 16);
          spr.drawString(failedLine, 4, 70);
      }
    } else {
    		// Use different colors to indicate valid RTC timestamp or not
    		if (isTimeSet()) {
	        spr.setTextColor(COL_PILL_ON, COL_BG);			// valid RTC

    		} else {
        	spr.setTextColor(COL_TEXT_MUTED, COL_BG);
    		}
        spr.drawString(PRINTDROP_VERSION " READY FOR UPLOAD", 4, 70);
        state.lastUploadEndMs = 0;
    }

    spr.pushSprite(0, 0);
}






void loop() {
#if 0
    static unsigned long lastTick = 0;
//    if (millis() - lastTick >= 100) {
    if (millis() - lastTick >= 1000) {
        lastTick = millis();
        renderNow();
    }
#endif
}		// loop

}  // namespace lcd
#endif // LCD_DISPAY