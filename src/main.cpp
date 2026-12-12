#include <Arduino.h>
#include <WiFi.h>
#include <WebServer.h>
#include <Preferences.h>
#include <PubSubClient.h>
#include <ArduinoJson.h>
#include <SPI.h>
#include <Adafruit_GFX.h>
#include <Fonts/FreeSansBold9pt7b.h>
#include <Fonts/FreeSansBold12pt7b.h>
#include <Fonts/FreeSansBold18pt7b.h>
#include <PNGdec.h>
#include "dashboard_background.h"

// ESP32-C3 SuperMini + NV3007 142x428 SPI module
// Logical layout is 428x142 landscape.

static constexpr int PIN_SCK  = 5;
static constexpr int PIN_MOSI = 4;
static constexpr int PIN_CS   = 7;
static constexpr int PIN_DC   = 6;
static constexpr int PIN_RST  = 3;
static constexpr int PIN_BL   = 10;

static constexpr uint16_t PANEL_W = 142;
static constexpr uint16_t PANEL_H = 428;
static constexpr uint16_t X_OFFSET = 12;
static constexpr int16_t W = 428;
static constexpr int16_t H = 142;

static constexpr uint16_t BLACK = 0x0000;
static constexpr uint16_t WHITE = 0xFFFF;
static constexpr uint16_t BLUE = 0x05FF;
static constexpr uint16_t YELLOW = 0xFFE0;
static constexpr uint16_t ORANGE = 0xFD20;
static constexpr uint16_t GREY = 0x7BEF;

SPISettings lcdSPI(20000000, MSBFIRST, SPI_MODE0);
static uint16_t fb[W * H];

class Canvas : public Adafruit_GFX {
public:
  Canvas() : Adafruit_GFX(W, H) {}
  void drawPixel(int16_t x, int16_t y, uint16_t c) override {
    if (x >= 0 && y >= 0 && x < W && y < H) fb[(size_t)y * W + x] = c;
  }
};
Canvas gfx;

static Preferences prefs;
static WebServer web(80);
static WiFiClient netClient;
static PubSubClient mqtt(netClient);
static char mqttHost[128] = "";
static char mqttTopic[128] = "";
static char mqttUser[64] = "";
static char mqttPass[64] = "";
static uint16_t mqttPort = 1883;
static bool portalMode = false;
static bool haveReading = false;
static float liveTemp = NAN, liveHum = NAN, livePress = NAN, liveAbsHum = NAN;
static float liveOutTemp = NAN, liveOutHum = NAN, liveOutAbsHum = NAN;

static void cmd(uint8_t c, const uint8_t *d = nullptr, size_t n = 0) {
  SPI.beginTransaction(lcdSPI);
  digitalWrite(PIN_CS, LOW);
  digitalWrite(PIN_DC, LOW);
  SPI.transfer(c);
  if (d && n) {
    digitalWrite(PIN_DC, HIGH);
    while (n--) SPI.transfer(*d++);
  }
  digitalWrite(PIN_CS, HIGH);
  SPI.endTransaction();
}

struct InitCmd { uint8_t cmd, len, data[4]; };

// Same NV3007 init sequence as the previously working color-test sketch.
static const InitCmd nv3007InitSequence[] = {
  {0xFF,1,{0xA5}}, {0x9A,1,{0x08}}, {0x9B,1,{0x08}}, {0x9C,1,{0xB0}},
  {0x9D,1,{0x16}}, {0x9E,1,{0xC4}}, {0x8F,2,{0x55,0x04}}, {0x84,1,{0x90}},
  {0x83,1,{0x7B}}, {0x85,1,{0x33}},
  {0x60,1,{0x00}}, {0x70,1,{0x00}}, {0x61,1,{0x02}}, {0x71,1,{0x02}},
  {0x62,1,{0x04}}, {0x72,1,{0x04}}, {0x6C,1,{0x29}}, {0x7C,1,{0x29}},
  {0x6D,1,{0x31}}, {0x7D,1,{0x31}}, {0x6E,1,{0x0F}}, {0x7E,1,{0x0F}},
  {0x66,1,{0x21}}, {0x76,1,{0x21}}, {0x68,1,{0x3A}}, {0x78,1,{0x3A}},
  {0x63,1,{0x07}}, {0x73,1,{0x07}}, {0x64,1,{0x05}}, {0x74,1,{0x05}},
  {0x65,1,{0x02}}, {0x75,1,{0x02}}, {0x67,1,{0x23}}, {0x77,1,{0x23}},
  {0x69,1,{0x08}}, {0x79,1,{0x08}}, {0x6A,1,{0x13}}, {0x7A,1,{0x13}},
  {0x6B,1,{0x13}}, {0x7B,1,{0x13}}, {0x6F,1,{0x00}}, {0x7F,1,{0x00}},
  {0x50,1,{0x00}}, {0x52,1,{0xD6}}, {0x53,1,{0x08}}, {0x54,1,{0x08}},
  {0x55,1,{0x1E}}, {0x56,1,{0x1C}},
  {0xA0,3,{0x2B,0x24,0x00}}, {0xA1,1,{0x87}}, {0xA2,1,{0x86}},
  {0xA5,1,{0x00}}, {0xA6,1,{0x00}}, {0xA7,1,{0x00}}, {0xA8,1,{0x36}},
  {0xA9,1,{0x7E}}, {0xAA,1,{0x7E}},
  {0xB9,1,{0x85}}, {0xBA,1,{0x84}}, {0xBB,1,{0x83}}, {0xBC,1,{0x82}},
  {0xBD,1,{0x81}}, {0xBE,1,{0x80}}, {0xBF,1,{0x01}}, {0xC0,1,{0x02}},
  {0xC1,1,{0x00}}, {0xC2,1,{0x00}}, {0xC3,1,{0x00}}, {0xC4,1,{0x33}},
  {0xC5,1,{0x7E}}, {0xC6,1,{0x7E}}, {0xC8,2,{0x33,0x33}}, {0xC9,1,{0x68}},
  {0xCA,1,{0x69}}, {0xCB,1,{0x6A}}, {0xCC,1,{0x6B}}, {0xCD,2,{0x33,0x33}},
  {0xCE,1,{0x6C}}, {0xCF,1,{0x6D}}, {0xD0,1,{0x6E}}, {0xD1,1,{0x6F}},
  {0xAB,2,{0x03,0x67}}, {0xAC,2,{0x03,0x6B}}, {0xAD,2,{0x03,0x68}},
  {0xAE,2,{0x03,0x6C}},
  {0xB3,1,{0x00}}, {0xB4,1,{0x00}}, {0xB5,1,{0x00}}, {0xB6,1,{0x32}},
  {0xB7,1,{0x7E}}, {0xB8,1,{0x7E}},
  {0xE0,1,{0x00}}, {0xE1,2,{0x03,0x0F}}, {0xE2,1,{0x04}}, {0xE3,1,{0x01}},
  {0xE4,1,{0x0E}}, {0xE5,1,{0x01}}, {0xE6,1,{0x19}}, {0xE7,1,{0x10}},
  {0xE8,1,{0x10}}, {0xEA,1,{0x12}}, {0xEB,1,{0xD0}}, {0xEC,1,{0x04}},
  {0xED,1,{0x07}}, {0xEE,1,{0x07}}, {0xEF,1,{0x09}}, {0xF0,1,{0xD0}},
  {0xF1,1,{0x0E}}, {0xF9,1,{0x17}}, {0xF2,4,{0x2C,0x1B,0x0B,0x20}},
  {0xE9,1,{0x29}}, {0xEC,1,{0x04}}, {0x35,1,{0x00}},
  {0x44,2,{0x00,0x10}}, {0x46,1,{0x10}},
  {0xFF,1,{0x00}}, {0x3A,1,{0x05}}, {0x00,0,{0x00}}
};

static void lcdInit() {
  digitalWrite(PIN_RST, HIGH); delay(100);
  digitalWrite(PIN_RST, LOW);  delay(120);
  digitalWrite(PIN_RST, HIGH); delay(120);

  for (const auto &e : nv3007InitSequence) {
    if (!e.len) break;
    cmd(e.cmd, e.data, e.len);
  }
  cmd(0x11); delay(200); // Sleep out
  cmd(0x29); delay(150); // Display on
}

static void setWindow(uint16_t x1, uint16_t y1, uint16_t x2, uint16_t y2) {
  x1 += X_OFFSET; x2 += X_OFFSET;
  uint8_t d[4] = {(uint8_t)(x1 >> 8), (uint8_t)x1,
                  (uint8_t)(x2 >> 8), (uint8_t)x2};
  cmd(0x2A, d, 4);
  d[0] = y1 >> 8; d[1] = y1; d[2] = y2 >> 8; d[3] = y2;
  cmd(0x2B, d, 4);
}

// Rotate logical 428x142 landscape framebuffer to physical 142x428 panel.
static void lcdFlush() {
  setWindow(0, 0, PANEL_W - 1, PANEL_H - 1);
  uint8_t line[PANEL_W * 2];

  SPI.beginTransaction(lcdSPI);
  digitalWrite(PIN_CS, LOW);
  digitalWrite(PIN_DC, LOW); SPI.transfer(0x2C);
  digitalWrite(PIN_DC, HIGH);

  for (int py = 0; py < PANEL_H; ++py) {
    int logicalX = W - 1 - py;
    for (int px = 0; px < PANEL_W; ++px) {
      uint16_t c = fb[(size_t)px * W + logicalX];
      line[px * 2] = c >> 8;
      line[px * 2 + 1] = c & 0xFF;
    }
    SPI.transferBytes(line, nullptr, sizeof(line));
  }
  digitalWrite(PIN_CS, HIGH);
  SPI.endTransaction();
}

// ---------------------- NV3007 climate dashboard ----------------------
// Fixed 428x142 layout. Left and right readings have dedicated columns;
// the central house is a visual divider and never sits behind text.

static const uint8_t SEGMENTS[10] = {
  0x3F,0x06,0x5B,0x4F,0x66,0x6D,0x7D,0x07,0x7F,0x6F
};

static constexpr uint16_t CYAN  = 0x3DDF;
static constexpr uint16_t ICE   = 0xEFFF;
static constexpr uint16_t CORAL = 0xF2AA;
static constexpr uint16_t PALE  = 0xC618;
static constexpr uint16_t RED   = 0xF800;


static void segH(int x,int y,int w,uint16_t c) {
  gfx.fillRoundRect(x,y,w,4,2,c);
}
static void segV(int x,int y,int h,uint16_t c) {
  gfx.fillRoundRect(x,y,4,h,2,c);
}

static void drawDigit(int x,int y,uint8_t n,uint16_t c) {
  const uint8_t s=SEGMENTS[n];
  if(s&0x01) segH(x+4,y,11,c);
  if(s&0x02) segV(x+15,y+4,13,c);
  if(s&0x04) segV(x+15,y+20,13,c);
  if(s&0x08) segH(x+4,y+33,11,c);
  if(s&0x10) segV(x,y+20,13,c);
  if(s&0x20) segV(x,y+4,13,c);
  if(s&0x40) segH(x+4,y+17,11,c);
}
static int drawNumber(int x,int y,const char *s,uint16_t c) {
  for(;*s;++s) {
    if(*s>='0'&&*s<='9') { drawDigit(x,y,(uint8_t)(*s-'0'),c); x+=21; }
    else if(*s=='-') { gfx.fillRoundRect(x+2,y+17,12,4,2,c); x+=16; }
    else if(*s=='+') {
      gfx.fillRoundRect(x+2,y+17,12,4,2,c);
      gfx.fillRoundRect(x+6,y+13,4,12,2,c); x+=16;
    } else if(*s=='.') { gfx.fillCircle(x+2,y+36,2,c); x+=7; }
  }
  return x;
}
static void drawText9(int x,int baseline,const char *s,uint16_t c) {
  gfx.setFont(&FreeSansBold9pt7b);
  gfx.setTextColor(c);
  gfx.setCursor(x,baseline);
  gfx.print(s);
  gfx.setFont();
}
static void drawText12(int x,int baseline,const char *s,uint16_t c) {
  gfx.setFont(&FreeSansBold12pt7b);
  gfx.setTextColor(c);
  gfx.setCursor(x,baseline);
  gfx.print(s);
  gfx.setFont();
}
static void drawText18(int x,int baseline,const char *s,uint16_t c) {
  gfx.setFont(&FreeSansBold18pt7b);
  gfx.setTextColor(c);
  gfx.setCursor(x,baseline);
  gfx.print(s);
  gfx.setFont();
}
static void drawDegreeC(int x,int baseline,uint16_t c) {
  // Match the main value's 12pt weight/height: degree is raised,
  // while the C shares the same baseline as the temperature digits.
  gfx.drawCircle(x+4,baseline-15,4,c);
  drawText12(x+12,baseline,"C",c);
}

// Solid weather cloud and rain drops.
static void drawCloudRain(int cx,int cy) {
  gfx.fillCircle(cx-9,cy+2,8,PALE);
  gfx.fillCircle(cx+1,cy-5,11,ICE);
  gfx.fillCircle(cx+12,cy+2,8,PALE);
  gfx.fillRoundRect(cx-17,cy-1,34,12,6,PALE);
  gfx.fillCircle(cx-3,cy-9,4,WHITE);
  gfx.drawLine(cx-10,cy+14,cx-13,cy+20,CYAN);
  gfx.drawLine(cx,cy+14,cx-3,cy+20,CYAN);
  gfx.drawLine(cx+10,cy+14,cx+7,cy+20,CYAN);
}

static void drawDrop(int cx,int cy,uint16_t color) {
  gfx.fillTriangle(cx,cy-11,cx-8,cy+1,cx+8,cy+1,color);
  gfx.fillCircle(cx,cy+2,8,color);
  gfx.drawLine(cx-3,cy+2,cx-1,cy+5,ICE);
}

static void drawBarometer(int cx,int cy) {
  gfx.fillCircle(cx,cy,11,ORANGE);
  gfx.fillCircle(cx,cy,8,BLACK);
  gfx.drawCircle(cx,cy,6,ICE);
  gfx.drawFastVLine(cx,cy-5,2,ICE);
  gfx.drawFastHLine(cx-5,cy,2,ICE);
  gfx.drawFastHLine(cx+4,cy,2,ICE);
  gfx.drawLine(cx,cy,cx+4,cy-4,CYAN);
  gfx.fillCircle(cx,cy,2,WHITE);
}

// A single thermometer glyph for indoor temperature (no little house inside a house).
static void drawThermometer(int cx,int cy) {
  gfx.fillCircle(cx,cy+8,7,CORAL);
  gfx.fillRoundRect(cx-3,cy-12,6,22,3,CORAL);
  gfx.fillCircle(cx,cy+8,3,RED);
  gfx.fillRoundRect(cx-1,cy-9,2,17,1,ICE);
}

// Main house: one unmistakable roof, two outer walls and a floor.
// No central wall, arrow, labels, or readings over the silhouette.
// House outline on the RIGHT, matching the approved 428x142 composition.
// Decode and draw the approved 428x142 PNG background into the framebuffer.
static PNG png;

// Ordered dithering is applied to the original 8-bit RGB PNG pixels,
// BEFORE reducing them to RGB565. This preserves average color in gradients.
static uint8_t quantizeDither(uint8_t value, uint8_t maxLevel, int x, int y) {
  static const uint8_t bayer4[4][4] = {
    { 0,  8,  2, 10},
    {12,  4, 14,  6},
    { 3, 11,  1,  9},
    {15,  7, 13,  5}
  };
  const uint16_t scaled = (uint16_t)value * maxLevel;
  uint8_t level = scaled / 255;
  const uint16_t remainder = scaled % 255;
  const uint16_t threshold = (uint16_t)bayer4[y & 3][x & 3] * 16;
  if (level < maxLevel && remainder > threshold) ++level;
  return level;
}

static int pngDraw(PNGDRAW *pDraw) {
  // This dashboard PNG is 8-bit truecolor RGB (3 bytes per pixel).
  // Read the native scanline so dithering happens before RGB565 quantization.
  const uint8_t *src = pDraw->pPixels;
  for (int x = 0; x < pDraw->iWidth && x < W; ++x) {
    const uint8_t r = src[x * 3 + 0];
    const uint8_t g = src[x * 3 + 1];
    const uint8_t b = src[x * 3 + 2];
    const uint16_t rr = quantizeDither(r, 31, x, pDraw->y);
    const uint16_t gg = quantizeDither(g, 63, x, pDraw->y);
    const uint16_t bb = quantizeDither(b, 31, x, pDraw->y);
    gfx.drawPixel(x, pDraw->y, (rr << 11) | (gg << 5) | bb);
  }
  return 1;
}

static bool drawBitmapBackground() {
  // PNGdec reads this image directly from flash; no PNG-sized DRAM buffer.
  constexpr size_t pngSize = sizeof(dashboardBackgroundPng);
  int rc = png.openFLASH(const_cast<uint8_t *>(dashboardBackgroundPng),
                         (int)pngSize, pngDraw);
  if (rc != PNG_SUCCESS) {
    Serial.printf("PNG openFLASH failed: %d, bytes=%u\n", rc, (unsigned)pngSize);
    return false;
  }
  Serial.printf("PNG info: %dx%d, bpp=%d, type=%d\\n",
                png.getWidth(), png.getHeight(), png.getBpp(), png.getPixelType());
  rc = png.decode(NULL, 0);
  if (rc != PNG_SUCCESS) {
    Serial.printf("PNG decode failed: %d (last=%d)\\n", rc, png.getLastError());
  }
  png.close();
  return rc == PNG_SUCCESS;
}

// Temporary demo values for checking the approved v5 layout on the panel.
// These constants will later be replaced by live sensor values.
static void drawTrendArrowUp(int x, int y, uint16_t color) {
  gfx.drawLine(x, y + 8, x, y - 7, color);
  gfx.drawLine(x, y - 7, x - 5, y - 2, color);
  gfx.drawLine(x, y - 7, x + 5, y - 2, color);
}

static void drawTrendArrowSteady(int x, int y, uint16_t color) {
  // Centered on the optical midline of the pressure text.
  gfx.drawLine(x - 7, y, x + 7, y, color);
  gfx.drawLine(x + 7, y, x + 2, y - 4, color);
  gfx.drawLine(x + 7, y, x + 2, y + 4, color);
}

struct TextMetrics {
  int16_t xOffset;
  uint16_t width;
};

static TextMetrics measureText(const char *s, const GFXfont *font) {
  gfx.setFont(font);
  int16_t x1, y1;
  uint16_t w, h;
  gfx.getTextBounds(s, 0, 0, &x1, &y1, &w, &h);
  gfx.setFont();
  return {x1, w};
}

static int textRightEdge(int cursorX, const char *s, const GFXfont *font) {
  const TextMetrics m = measureText(s, font);
  return cursorX + m.xOffset + m.width;
}

static int centeredCursorX(int centerX, const char *s, const GFXfont *font) {
  const TextMetrics m = measureText(s, font);
  return centerX - m.xOffset - (int)m.width / 2;
}

static void drawTextAtCenter(int centerX, int baseline, const char *s,
                             const GFXfont *font, uint16_t color) {
  const int x = centeredCursorX(centerX, s, font);
  gfx.setFont(font);
  gfx.setTextColor(color);
  gfx.setCursor(x, baseline);
  gfx.print(s);
  gfx.setFont();
}

static void drawCustomPlus(int x, int centerY, uint16_t color) {
  gfx.fillRect(x - 4, centerY - 1, 9, 2, color);
  gfx.fillRect(x - 1, centerY - 5, 2, 11, color);
}

// =====================================================================
// EDITABLE DASHBOARD LAYOUT
// Change only this block to adjust displayed text and its appearance.
//
// Coordinates are in the logical 428x142 landscape canvas.
// x = left edge for ALIGN_LEFT, center point for ALIGN_CENTER,
//     right edge for ALIGN_RIGHT.
// y = text baseline (not the top edge).
// Font choices: &FreeSansBold9pt7b, &FreeSansBold12pt7b,
//               &FreeSansBold18pt7b
// Colors are RGB565. Examples: WHITE, 0xFFDF (warm white), 0x07FF (cyan).
// =====================================================================

enum TextAlign : uint8_t { ALIGN_LEFT, ALIGN_CENTER, ALIGN_RIGHT };

struct DashboardText {
  const char *text;
  const GFXfont *font;
  uint16_t color;
  int16_t x;
  int16_t y;
  TextAlign align;
  bool addDegreeC;   // Draw a degree mark and C after the text.
};

// Edit the values below. Each row is independent.
static const DashboardText DASHBOARD_TEXT[] = {
  // Text             Font                    Color   X    Y    Align         °C
  {"+22.2",           &FreeSansBold18pt7b,    WHITE,  74,  36,  ALIGN_LEFT,   true},
  {"65% / 12.8 g/m3", &FreeSansBold12pt7b,    WHITE,  58,  72,  ALIGN_LEFT,   false},
  {"760 mmHg",        &FreeSansBold12pt7b,    WHITE,  58, 108,  ALIGN_LEFT,   false},
  {"+24.7",           &FreeSansBold12pt7b,    0xFFDF, 329,  72,  ALIGN_CENTER, true},
  {"52% / 10.4",      &FreeSansBold12pt7b,    0xFFDF, 329, 108, ALIGN_CENTER, false},
};

// Trend arrows are also independently positioned.
static constexpr int16_t TEMP_ARROW_X = 177;
static constexpr int16_t TEMP_ARROW_Y = 22;
static constexpr int16_t PRESSURE_ARROW_X = 190;
static constexpr int16_t PRESSURE_ARROW_Y = 101;

static void drawDashboardText(const DashboardText &item) {
  gfx.setFont(item.font);
  int16_t x1, y1;
  uint16_t w, h;
  gfx.getTextBounds(item.text, 0, 0, &x1, &y1, &w, &h);

  int16_t cursorX = item.x;
  if (item.align == ALIGN_CENTER) cursorX -= (int16_t)w / 2 + x1;
  else if (item.align == ALIGN_RIGHT) cursorX -= (int16_t)w + x1;

  gfx.setTextColor(item.color);
  gfx.setCursor(cursorX, item.y);
  gfx.print(item.text);
  gfx.setFont();

  if (item.addDegreeC) {
    // Degree mark and C inherit the configured text size and baseline.
    const int16_t right = cursorX + x1 + (int16_t)w;
    const int16_t fontSize = (item.font == &FreeSansBold18pt7b) ? 18 :
                             (item.font == &FreeSansBold12pt7b) ? 12 : 9;
    const int16_t radius = (fontSize >= 18) ? 4 : (fontSize >= 12 ? 3 : 2);
    const int16_t degreeX = right + 5;
    const int16_t degreeY = item.y - (fontSize >= 18 ? 16 : fontSize >= 12 ? 12 : 9);
    gfx.drawCircle(degreeX, degreeY, radius, item.color);

    gfx.setFont(item.font);
    gfx.setTextColor(item.color);
    gfx.setCursor(degreeX + radius + 4, item.y);
    gfx.print("C");
    gfx.setFont();
  }
}

static void drawDashboardReadings() {
  DashboardText rows[sizeof(DASHBOARD_TEXT) / sizeof(DASHBOARD_TEXT[0])];
  memcpy(rows, DASHBOARD_TEXT, sizeof(rows));
  char indoorTemp[16], indoorHum[32], pressure[24], outdoorTemp[16], outdoorHum[32];
  if (haveReading) {
    snprintf(indoorTemp, sizeof(indoorTemp), "%+.1f", liveTemp);
    snprintf(indoorHum, sizeof(indoorHum), "%.0f%% / %.1f g/m3", liveHum, liveAbsHum);
    snprintf(pressure, sizeof(pressure), "%.1f mmHg", livePress);
    snprintf(outdoorTemp, sizeof(outdoorTemp), "%+.1f", liveOutTemp);
    snprintf(outdoorHum, sizeof(outdoorHum), "%.0f%% / %.1f", liveOutHum, liveOutAbsHum);
    rows[0].text = indoorTemp; rows[1].text = indoorHum; rows[2].text = pressure;
    rows[3].text = outdoorTemp; rows[4].text = outdoorHum;
  }
  for (const DashboardText &item : rows) {
    drawDashboardText(item);
  }

  drawTrendArrowUp(TEMP_ARROW_X, TEMP_ARROW_Y, WHITE);
  drawTrendArrowSteady(PRESSURE_ARROW_X, PRESSURE_ARROW_Y, WHITE);
}

static void drawDashboard() {
  if (!drawBitmapBackground()) {
    gfx.fillScreen(BLACK);
    Serial.println("ERROR: dashboard PNG decode failed");
  } else {
    Serial.println("Dashboard PNG decoded: 428x142");
    drawDashboardReadings();
  }
  lcdFlush();
}


static String htmlEscape(const String &s) {
  String o; o.reserve(s.length());
  for (char c : s) { if (c=='&') o += F("&amp;"); else if(c=='<') o += F("&lt;"); else if(c=='>') o += F("&gt;"); else if(c=='"') o += F("&quot;"); else o += c; }
  return o;
}
static void page() {
  String h = F("<!doctype html><html lang='uk'><meta name='viewport' content='width=device-width,initial-scale=1'><meta charset='utf-8'><title>NV3007 налаштування</title><style>body{font:16px system-ui;background:#101820;color:#eef;margin:0;padding:24px}main{max-width:520px;margin:auto;background:#1c2a35;padding:24px;border-radius:16px}label{display:block;margin:14px 0 5px}input{box-sizing:border-box;width:100%;padding:12px;border-radius:8px;border:1px solid #526575;background:#101820;color:#fff}button{margin-top:22px;padding:12px 20px;background:#20b8a6;border:0;border-radius:8px;font-weight:bold}.hint{color:#b7c5ce;font-size:14px}</style><main><h1>NV3007</h1><p>Налаштування Wi‑Fi та MQTT</p><form method='post' action='/save'><label>Wi‑Fi мережа</label><input name='ssid' required><label>Пароль Wi‑Fi</label><input name='wifi' type='password'><label>MQTT сервер або IP</label><input name='host' required><label>Порт</label><input name='port' type='number' value='1883'><label>Топік з JSON показниками</label><input name='topic' required placeholder='sensors/weather'><label>MQTT користувач (якщо потрібен)</label><input name='user'><label>MQTT пароль (якщо потрібен)</label><input name='pass' type='password'><button>Зберегти і перезапустити</button></form><p class='hint'>Повідомлення в топіку має бути JSON з полями temp, humidity_pct, pressure_mmhg, abs_humidity_gm3, out_temp_c, out_humidity_pct та out_abs_humidity_gm3.</p></main></html>");
  prefs.begin("nv3007", true);
  String savedSsid=prefs.getString("ssid",""), savedHost=prefs.getString("host","");
  String savedTopic=prefs.getString("topic",""), savedUser=prefs.getString("user","");
  uint16_t savedPort=prefs.getUShort("port",1883);
  prefs.end();
  h.replace("name='ssid' required", "name='ssid' value='"+htmlEscape(savedSsid)+"' required");
  h.replace("name='host' required", "name='host' value='"+htmlEscape(savedHost)+"' required");
  h.replace("name='topic' required", "name='topic' value='"+htmlEscape(savedTopic)+"' required");
  h.replace("name='user'", "name='user' value='"+htmlEscape(savedUser)+"'");
  h.replace("name='port' type='number' value='1883'", "name='port' type='number' value='"+String(savedPort)+"'");
  web.send(200, "text/html; charset=utf-8", h);
}
static void saveSettings() {
  prefs.begin("nv3007", false);
  prefs.putString("ssid", web.arg("ssid"));
  if(web.arg("wifi").length()) prefs.putString("wifi", web.arg("wifi"));
  prefs.putString("host", web.arg("host")); prefs.putString("topic", web.arg("topic"));
  prefs.putString("user", web.arg("user"));\n  if(web.arg("pass").length()) prefs.putString("pass", web.arg("pass"));
  prefs.putUShort("port", (uint16_t)web.arg("port").toInt());
  prefs.end();
  web.send(200, "text/html; charset=utf-8", "<meta charset='utf-8'><p>Збережено. Пристрій перезапускається…</p>");
  delay(700); ESP.restart();
}
static void startWeb() {
  web.on("/", HTTP_GET, page); web.on("/save", HTTP_POST, saveSettings);
  web.onNotFound([](){ web.sendHeader("Location", "/", true); web.send(302, "text/plain", ""); });
  web.begin();
}
static void loadSettings() {
  prefs.begin("nv3007", true);
  String host=prefs.getString("host",""), topic=prefs.getString("topic","");
  String user=prefs.getString("user",""), pass=prefs.getString("pass","");
  mqttPort=prefs.getUShort("port",1883);
  strlcpy(mqttHost,host.c_str(),sizeof(mqttHost)); strlcpy(mqttTopic,topic.c_str(),sizeof(mqttTopic));
  strlcpy(mqttUser,user.c_str(),sizeof(mqttUser)); strlcpy(mqttPass,pass.c_str(),sizeof(mqttPass));
  String ssid=prefs.getString("ssid",""), wifi=prefs.getString("wifi","");
  prefs.end();
  portalMode=ssid.isEmpty();
  if (portalMode) {
    WiFi.mode(WIFI_AP); WiFi.softAP("NV3007-Setup");
    Serial.println("Setup portal: connect to NV3007-Setup and open http://192.168.4.1");
  } else {
    WiFi.mode(WIFI_STA); WiFi.begin(ssid.c_str(),wifi.c_str());
    Serial.print("Connecting to Wi-Fi");
    uint32_t started=millis();
    while(WiFi.status()!=WL_CONNECTED && millis()-started<20000){delay(300);Serial.print(".");}
    Serial.println();
    if(WiFi.status()==WL_CONNECTED) Serial.printf("Settings page: http://%s/\n",WiFi.localIP().toString().c_str());
    else { WiFi.mode(WIFI_AP); WiFi.softAP("NV3007-Setup"); portalMode=true; Serial.println("Wi-Fi failed; setup AP at 192.168.4.1"); }
  }
  startWeb();
  if(!portalMode) mqtt.setServer(mqttHost,mqttPort);
}
static void mqttMessage(char *topic, uint8_t *payload, unsigned int length) {
  StaticJsonDocument<1024> doc;
  if(deserializeJson(doc,payload,length)){Serial.println("MQTT: invalid JSON");return;}
  liveTemp=doc["temp"].is<float>() ? doc["temp"].as<float>() : doc["temp_aht_c"].as<float>();
  liveHum=doc["hum"].is<float>() ? doc["hum"].as<float>() : doc["humidity_pct"].as<float>();
  livePress=doc["press"].is<float>() ? doc["press"].as<float>() : doc["pressure_mmhg"].as<float>();
  liveAbsHum=doc["abs_humidity_gm3"].as<float>();
  liveOutTemp=doc["out_temp"].is<float>() ? doc["out_temp"].as<float>() : doc["out_temp_c"].as<float>();
  liveOutHum=doc["out_humidity_pct"].as<float>();
  liveOutAbsHum=doc["out_abs_humidity_gm3"].as<float>();
  haveReading=isfinite(liveTemp)&&isfinite(liveHum)&&isfinite(livePress);
  Serial.printf("MQTT data received (%u bytes)\n",length);
}
static void ensureMqtt() {
  if(portalMode || WiFi.status()!=WL_CONNECTED || mqttHost[0]==0 || mqttTopic[0]==0 || mqtt.connected()) return;
  String clientId="nv3007-"+String((uint32_t)ESP.getEfuseMac(),HEX);
  bool ok = mqttUser[0] ? mqtt.connect(clientId.c_str(),mqttUser,mqttPass) : mqtt.connect(clientId.c_str());
  if(ok){mqtt.subscribe(mqttTopic); Serial.printf("MQTT connected; subscribed: %s\n",mqttTopic);}
}

void setup() {
  Serial.begin(115200);
  delay(300);

  pinMode(PIN_CS, OUTPUT);
  pinMode(PIN_DC, OUTPUT);
  pinMode(PIN_RST, OUTPUT);
  pinMode(PIN_BL, OUTPUT);
  digitalWrite(PIN_CS, HIGH);
  digitalWrite(PIN_DC, HIGH);
  digitalWrite(PIN_BL, HIGH);

  SPI.begin(PIN_SCK, -1, PIN_MOSI, PIN_CS);
  lcdInit();

  Serial.println("NV3007 weather dashboard");
  loadSettings();
  mqtt.setCallback(mqttMessage);
  drawDashboard();
  Serial.println("Dashboard rendered");
}

void loop() {
  web.handleClient();
  static uint32_t lastMqttAttempt=0;
  if(!portalMode && !mqtt.connected() && millis()-lastMqttAttempt>=5000) {
    lastMqttAttempt=millis(); ensureMqtt();
  }
  if(!portalMode) mqtt.loop();
  static uint32_t redrawAt=0;
  if(haveReading && millis()-redrawAt>=5000) { drawDashboard(); redrawAt=millis(); }
  delay(5);
}
