#ifdef LCD_DISPLAY
// 
// If LCD_DISPLAY is defined, then use TFT_eSPI to control it
//
#include <Preferences.h>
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
Preferences prefs;

const char* kNamespace = "printdrop";		// FIXME: this should be common with net.cpp and anything else which touches NVS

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

// Works like prefs.getString *BUT* if the key does not exist, creates it and stores the default
String getOrInitString(const char* key, const String defaultValue = "") {
  if (prefs.isKey(key)) {
    return prefs.getString(key, defaultValue);
  }
  
  prefs.putString(key, defaultValue);
  Serial.printf("[lcd] NVS key '%s' initialized to: '%s'\n", key, defaultValue.c_str());
  return defaultValue;
}

// Works like prefs.getUChar *BUT* if the key does not exist, creates it and stores the default
uint8_t getOrInitUChar(const char* key, const uint8_t defaultValue = 0) {
  if (prefs.isKey(key)) {
    return prefs.getUChar(key, defaultValue);
  }
  
  prefs.putUChar(key, defaultValue);
  Serial.printf("[lcd] NVS key '%s' initialized to: '%d'\n", key, defaultValue);
  return defaultValue;
}

// Return TRUE if realtime clock (RTC) has been set
bool isTimeSet() {
  struct tm timeinfo;
  return getLocalTime(&timeinfo, 0); // 0 ms timeout = instant check
}

static void drawBootLogo() {
    const int16_t w = tft.width();
    const int16_t h = tft.height();
    const size_t expectedBytes = (size_t)w * (size_t)h * sizeof(uint16_t);

		// If have graphical boot logo, use that and exit
    if (img_t_bootlogo_size >= expectedBytes) {
        tft.pushImage(0, 0, w, h, (const uint16_t *)img_t_bootlogo_map);
        return;
    }

		// ------------------------------------ Generate text boot "logo" if no graphic -----------------------------------
    const int16_t halfH = h / 2;
    tft.fillScreen(COL_BG);

    // --- Top Half (0 .. halfH): "PrintDropLCD" in largest fitting font/scale ---
    const char* title = PRINTDROP_NAME; // "PrintDropLCD"
    const uint8_t candidateFonts[] = {4, 2, 1};
    uint8_t bestFont = 1;
    uint8_t bestSize = 1;
    int32_t bestArea = 0;

    for (uint8_t f : candidateFonts) {
        tft.setTextFont(f);
        tft.setTextSize(1);
        int16_t baseW = tft.textWidth(title);
        int16_t baseH = tft.fontHeight();
        if (baseW <= 0 || baseH <= 0) continue;

        uint8_t maxScaleW = (w - 2) / baseW;
        uint8_t maxScaleH = halfH / baseH;
        uint8_t scale = std::min(maxScaleW, maxScaleH);
        if (scale >= 1) {
            int32_t area = (int32_t)(baseW * scale) * (int32_t)(baseH * scale);
            if (area > bestArea) {
                bestArea = area;
                bestFont = f;
                bestSize = scale;
            }
        }
    }

    tft.setTextFont(bestFont);
    tft.setTextSize(bestSize);
    tft.setTextDatum(MC_DATUM);
    tft.setTextColor(COL_TEXT_MAIN, COL_BG);
    tft.drawString(title, w / 2, halfH / 2);

    // --- Bottom Half (halfH .. h): Board ID on line 1, Version + Build Date on line 2 ---
    const char* line1 = PIO_BOARD_ID;
    char line2[48];
    snprintf(line2, sizeof(line2), "%s  %s", PRINTDROP_VERSION, __DATE__);

    uint8_t subFont = 2;
    tft.setTextFont(subFont);
    tft.setTextSize(1);
    if (tft.textWidth(line1) > (w - 4) || tft.textWidth(line2) > (w - 4) || (tft.fontHeight() * 2 + 2) > halfH) {
        subFont = 1;
        tft.setTextFont(subFont);
    }

    const int16_t lineH = tft.fontHeight();
    const int16_t gap = std::max<int16_t>(2, (halfH - (lineH * 2)) / 3);
    const int16_t line1Y = halfH + gap + (lineH / 2);
    const int16_t line2Y = line1Y + lineH + gap;

    tft.setTextDatum(MC_DATUM);
    tft.setTextColor(COL_BAR_NORM, COL_BG);
    tft.drawString(line1, w / 2, line1Y);

    tft.setTextColor(COL_TEXT_MUTED, COL_BG);
    tft.drawString(line2, w / 2, line2Y);

    // Reset text size to 1 so subsequent rendering is unaffected
    tft.setTextSize(1);
}

void UpdateLCDparamsFromNVS() {
#if !defined(LCD_ORIENT0) && !defined(LCD_ORIENT1) && !defined(LCD_ORIENT2) && !defined(LCD_ORIENT3)
    // Fallback: populate all 4 with numeric labels (or flag numeric-only mode)
    #define LCD_ORIENT0 "0"
    #define LCD_ORIENT1 "1"
    #define LCD_ORIENT2 "2"
    #define LCD_ORIENT3 "3"
#else
    // At least one was defined: leave the undefined ones empty so the UI hides them
    #ifndef LCD_ORIENT0
        #define LCD_ORIENT0 ""
    #endif
    #ifndef LCD_ORIENT1
        #define LCD_ORIENT1 ""
    #endif
    #ifndef LCD_ORIENT2
        #define LCD_ORIENT2 ""
    #endif
    #ifndef LCD_ORIENT3
        #define LCD_ORIENT3 ""
    #endif
#endif

	// Opened read-write: a read-only open of a namespace that does not exist
	// yet logs an nvs_open NOT_FOUND error on every first boot. Opening for
	// write creates it silently; nothing is written unless saveConfig runs.
	prefs.begin(kNamespace, false);

	state.lcdOrient       = getOrInitUChar("lcdOrient",LCD_DEFAULT_ORIENT);
	state.lcdOrientTxt[0] = getOrInitString("lcdOrientTxt0",LCD_ORIENT0);
	state.lcdOrientTxt[1] = getOrInitString("lcdOrientTxt1",LCD_ORIENT1);
	state.lcdOrientTxt[2] = getOrInitString("lcdOrientTxt2",LCD_ORIENT2);
	state.lcdOrientTxt[3] = getOrInitString("lcdOrientTxt3",LCD_ORIENT3);

	prefs.end();
	tft.setRotation(state.lcdOrient);
	tft.fillScreen(TFT_BLACK);
  Serial.printf("[lcd] parameters: %d, {\"%s\", \"%s\", \"%s\", \"%s\"}\n", 
  	state.lcdOrient, state.lcdOrientTxt[0].c_str(), state.lcdOrientTxt[1].c_str(), state.lcdOrientTxt[2].c_str(), state.lcdOrientTxt[3].c_str());
	renderNow();
}

bool saveLCDconfig(uint8_t lcdOrient, const String& lcdOrientTxt0, const String& lcdOrientTxt1, const String& lcdOrientTxt2, const String& lcdOrientTxt3) {
	if (!prefs.begin(kNamespace, false)) return false;

	state.lcdOrient       = lcdOrient;
	state.lcdOrientTxt[0] = lcdOrientTxt0;
	state.lcdOrientTxt[1] = lcdOrientTxt1;
	state.lcdOrientTxt[2] = lcdOrientTxt2;
	state.lcdOrientTxt[3] = lcdOrientTxt3;

	prefs.putUChar("lcdOrient", lcdOrient);
	prefs.putString("lcdOrientTxt0", lcdOrientTxt0);
	prefs.putString("lcdOrientTxt1", lcdOrientTxt1);
	prefs.putString("lcdOrientTxt2", lcdOrientTxt2);
	prefs.putString("lcdOrientTxt3", lcdOrientTxt3);

	prefs.end();
	tft.setRotation(state.lcdOrient);
	tft.fillScreen(TFT_BLACK);
  Serial.printf("[lcd] orientation: %d, {\"%s\", \"%s\", \"%s\", \"%s\"}\n", lcdOrient, lcdOrientTxt0.c_str(), lcdOrientTxt1.c_str(), lcdOrientTxt2.c_str(), lcdOrientTxt3.c_str());
	renderNow();

	return true;
}

void resetLCDconfig() {
    if (!prefs.begin(kNamespace, false)) return;
    prefs.remove("lcdOrient");
    prefs.remove("lcdOrientTxt0");
    prefs.remove("lcdOrientTxt1");
    prefs.remove("lcdOrientTxt2");
    prefs.remove("lcdOrientTxt3");
    prefs.end();
    UpdateLCDparamsFromNVS();
    Serial.printf("[lcd] Orientation reset to defaults\n");
}

void begin() {

  // Enable LCD backlight (try HIGH if LOW keeps the screen dark)
  pinMode(TFT_BL, OUTPUT);
  digitalWrite(TFT_BL, LOW);

  tft.init();
	UpdateLCDparamsFromNVS();
	tft.setRotation(state.lcdOrient);
  Serial.printf("[lcd] Orientation set to '%s' (%d)\n", state.lcdOrientTxt[state.lcdOrient].c_str(),state.lcdOrient);
	

  tft.fillScreen(TFT_BLACK);
  // LVGL uint8_t arrays are little-endian RGB565; swap bytes for SPI pushImage
  tft.setSwapBytes(true);
  
  drawBootLogo();

	// Setup sprite for off-screen updates
  spr.setColorDepth(16);
  spr.createSprite(tft.width(), tft.height());
  spr.setSwapBytes(true);

}

void renderNow() {
    const int16_t w = spr.width();
    const int16_t h = spr.height();
    const int16_t pad = std::max<int16_t>(4, w / 40);

    // Derive proportional vertical zones (matches 160x80: div1Y=39, div2Y=67)
    const int16_t div1Y  = (h * 39) / 80;
    const int16_t div2Y  = (h * 67) / 80;
    const int16_t zone1H = div1Y;
    const int16_t zone2H = div2Y - div1Y;
    const int16_t zone3H = h - div2Y;

    // Pick font & scale factor suited to screen dimensions (1x on 160x80, 2x on 320x240)
    const uint8_t scale   = std::max<uint8_t>(1, std::min<int16_t>(w / 160, h / 80));
    const uint8_t topFont = (zone1H >= 36 * scale) ? 2 : 1;
    const uint8_t subFont = (zone2H >= 36 * scale) ? 2 : 1;

//DEBUG	Serial.printf("[lcd] renderNow() Zone 1: isUploading=%u %u%% %u %u\n",state.isUploading,(unsigned)state.uploadPct,state.lastUploadEndMs,millis());
    spr.fillSprite(COL_BG);
    spr.setTextSize(scale);

    // =========================================================================
    // ZONE 1: NETWORK & CLIENT PILL (0 .. div1Y)
    // =========================================================================
    spr.setTextFont(topFont);
    spr.setTextDatum(TL_DATUM);

    // Exact 160x80 parity: row1Y = 2, row2Y = 20, maxTopChars = 19
    const int16_t row1Y = (zone1H - (spr.fontHeight() * 2) - (2 * scale)) / 2;
    const int16_t row2Y = row1Y + spr.fontHeight() + (2 * scale);
    const int16_t avgTopCharW = std::max<int16_t>(1, spr.textWidth("0"));
    const int16_t maxTopChars = std::max<int16_t>(19, (w - pad * 2) / avgTopCharW);

    // 1. SSID or URL on Row 1
    if (net::isAccessPoint()) {
        spr.setTextColor(COL_BAR_NORM, COL_BG);
        spr.drawString(truncateText(state.ssid, maxTopChars), pad, row1Y);
    } else {
        char urlBuf[64];
        snprintf(urlBuf, sizeof(urlBuf), "http://%s", state.ssid.c_str());
        spr.setTextColor(COL_TEXT_MAIN, COL_BG);
        spr.drawString(truncateText(urlBuf, maxTopChars), pad, row1Y);
    }

    // 2. IP Address on Row 2 (exact 160x80 parity: ipX = 26)
    spr.setTextColor(COL_TEXT_MUTED, COL_BG);
    spr.drawString("IP:", pad, row2Y);
    const int16_t ipX = pad + spr.textWidth("IP: ");
    spr.setTextColor(COL_TEXT_MAIN, COL_BG);
    spr.drawString(state.ip, ipX, row2Y);

    // 3. Client Count Pill aligned with IP row (exact 160x80 parity: x=142, y=21, w=14, h=15)
    spr.setTextFont(1);
    spr.setTextSize(scale);
    char cliBuf[10];
    snprintf(cliBuf, sizeof(cliBuf), "%u", state.clientCount);
    const int16_t cliPillW = std::max<int16_t>(14 * scale, spr.textWidth(cliBuf) + 8 * scale);
    const int16_t cliPillH = spr.fontHeight() + (7 * scale);
    const int16_t cliPillX = w - pad - cliPillW;
    const int16_t cliPillY = row2Y + (1 * scale);
    const uint16_t pillColor = (state.clientCount > 0) ? COL_PILL_ON : COL_PILL_OFF;

    spr.fillRoundRect(cliPillX, cliPillY, cliPillW, cliPillH, 3 * scale, pillColor);
    spr.setTextDatum(MC_DATUM);
    spr.setTextColor(COL_TEXT_MAIN, pillColor);
    spr.drawString(cliBuf, cliPillX + ((cliPillW + 1) / 2), cliPillY + ((cliPillH + 1) / 2));

    spr.drawFastHLine(pad, div1Y, w - pad * 2, COL_DIVIDER);

    // =========================================================================
    // ZONE 2: STORAGE OR LIVE UPLOAD PROGRESS BAR (div1Y .. div2Y)
    // =========================================================================
    spr.setTextFont(subFont);
    spr.setTextSize(scale);

    if (!state.sdMounted) {
        spr.setTextDatum(MC_DATUM);
        spr.setTextColor(COL_BAR_CRIT, COL_BG);
        spr.drawString("! NO SD CARD DETECTED !", w / 2, div1Y + (zone2H / 2));
    } else {
        uint8_t barPct = 0;
        uint16_t barColor = COL_BAR_NORM;
        // Exact 160x80 parity: z2TopY = 43
        const int16_t z2TopY = div1Y + (4 * scale);

        if (state.isUploading) {
//DEBUG	Serial.printf("[lcd] renderNow() Zone 2: isUploading=%u %u%% %u %u\n",state.isUploading,(unsigned)state.uploadPct,state.lastUploadEndMs,millis());
            barPct = constrain(state.uploadPct, 0, 100);
            barColor = COL_RX_ACTIVE;

            spr.setTextDatum(TL_DATUM);
            spr.setTextColor(COL_RX_ACTIVE, COL_BG);
            spr.drawString("UPLOADING...", pad, z2TopY);

            spr.setTextDatum(TR_DATUM);
            spr.setTextColor(COL_TEXT_MAIN, COL_BG);
            char ratioStr[32];
            snprintf(ratioStr, sizeof(ratioStr), "%s/%s",
                     metric(state.uploadProgress).c_str(), metric(state.uploadSize).c_str());
            spr.drawString(ratioStr, w - pad, z2TopY);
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
            spr.drawString(sdBuf, pad, z2TopY);

            // SD Mode Pill aligned to the right edge (exact 160x80 parity: x=156-w, y=41, h=11)
#ifdef USE_SDIO
            uint16_t modePillColor = (SDMMC_WIDTH > 1) ? COL_PILL_ON : COL_PILL_OFF;
            constexpr char modePillText[] = "SDIO";
#else
            uint16_t modePillColor = COL_PILL_OFF;
            constexpr char modePillText[] = "SPI";
#endif
            const int16_t modePillW = spr.textWidth(modePillText) + (6 * scale);
            const int16_t modePillH = spr.fontHeight() + (3 * scale);
            const int16_t modePillX = w - pad - modePillW;
            const int16_t modePillY = div1Y + (2 * scale);

            spr.fillRoundRect(modePillX, modePillY, modePillW, modePillH, 3 * scale, modePillColor);
            spr.setTextDatum(MC_DATUM);
            spr.setTextColor(COL_TEXT_MAIN, modePillColor);
            spr.drawString(modePillText, modePillX + ((modePillW + 1) / 2), modePillY + ((modePillH + 1) / 2));
        }

        // Progress bar + right-aligned percentage label (exact 160x80 parity: barW=122, barY=55, barH=9, pctX=131, pctY=56)
        char rightPct[6];
        snprintf(rightPct, sizeof(rightPct), "%u%%", barPct);
        const int16_t pctGap  = pad + (1 * scale);
        const int16_t pctColW = spr.textWidth("100%") + pctGap;
        const int16_t barX    = pad;
        const int16_t barW    = w - (pad * 2) - pctColW;
        const int16_t barH    = std::max<int16_t>(9, (zone2H * 9) / 28);
        const int16_t barY    = div1Y + (zone2H / 2) + (2 * scale);

        spr.fillRect(barX, barY, barW, barH, COL_BAR_TRACK);
        spr.drawRect(barX, barY, barW, barH, COL_DIVIDER);

        const int16_t fillW = ((barW - 2) * barPct) / 100;
        if (fillW > 0) {
            spr.fillRect(barX + 1, barY + 1, fillW, barH - 2, barColor);
        }

        spr.setTextDatum(TL_DATUM);
        spr.setTextColor(COL_TEXT_MAIN, COL_BG);
        spr.drawString(rightPct, barX + barW + pctGap, barY + (1 * scale));
    }

    spr.drawFastHLine(pad, div2Y, w - pad * 2, COL_DIVIDER);

    // =========================================================================
    // ZONE 3: STATUS TICKER FOOTER (div2Y .. h)
    // =========================================================================
    const uint8_t footFont = (zone3H >= 20 * scale) ? 2 : 1;
    spr.setTextFont(footFont);
    spr.setTextSize(scale);
    spr.setTextDatum(TL_DATUM);

    // Exact 160x80 parity: footY = 70, maxFootChars = 25 (19 for RX, 16 for SAVED/FAILED)
    const int16_t footY = div2Y + std::max<int16_t>(3, (zone3H - spr.fontHeight()) / 2 + 1);
    const int16_t avgFootCharW = std::max<int16_t>(1, spr.textWidth("0"));
    const int16_t maxFootChars = std::max<int16_t>(25, (w - pad * 2) / avgFootCharW);

//DEBUG	Serial.printf("[lcd] renderNow() Zone 3: isUploading=%u %u%% %u %u\n",state.isUploading,(unsigned)state.uploadPct,state.lastUploadEndMs,millis());
    if (state.isUploading) {
        spr.setTextColor(COL_RX_ACTIVE, COL_BG);
        String rxLine = "^RX:" + truncateText(state.uploadFile, std::max<int16_t>(6, maxFootChars - 6));
        spr.drawString(rxLine, pad, footY);
    } else if (state.lastUploadEndMs > 0 && (millis() - state.lastUploadEndMs < 1500)) {
        if (state.uploadSuccess) {
            spr.setTextColor(COL_PILL_ON, COL_BG);
            String doneLine = "+SAVED:" + truncateText(state.uploadFile, std::max<int16_t>(6, maxFootChars - 9));
            spr.drawString(doneLine, pad, footY);
        } else {
            spr.setTextColor(COL_BAR_CRIT, COL_BG);
            String failedLine = "+FAILED:" + truncateText(state.uploadFile, std::max<int16_t>(6, maxFootChars - 9));
            spr.drawString(failedLine, pad, footY);
        }
    } else {
        if (isTimeSet()) {
            spr.setTextColor(COL_PILL_ON, COL_BG); // valid RTC
        } else {
            spr.setTextColor(COL_TEXT_MUTED, COL_BG);
        }
        spr.drawString(truncateText(PRINTDROP_VERSION " READY FOR UPLOAD", maxFootChars), pad, footY);
        state.lastUploadEndMs = 0;
    }

    // Reset sprite text size to 1
    spr.setTextSize(1);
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