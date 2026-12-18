#include <Arduino.h>
#include <WiFi.h>
#include <WebServer.h>
#include <Preferences.h>
#include <PubSubClient.h>
#include <ArduinoJson.h>
#include <time.h>
#include <SPI.h>
#include <Adafruit_GFX.h>
#include <Fonts/FreeSans9pt7b.h>
#include <Fonts/FreeSans12pt7b.h>
#include <Fonts/FreeSans18pt7b.h>
#include <Fonts/FreeSans24pt7b.h>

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
static char mqttHost[128] = "", mqttTopic[128] = "", mqttOutsideTopic[128] = "/sensoroutside", mqttUser[64] = "", mqttPass[64] = "";
static uint16_t mqttPort = 1883;
static bool wifiConfigured = false, haveReading = false;
static bool previousDisplayWifi = false, previousDisplayMqtt = false;
static uint8_t dayBrightness = 180, nightBrightness = 40, appliedBrightness = 255;
static uint16_t nightStartMinute = 22 * 60, nightEndMinute = 7 * 60;
static char ntpServer[96] = "pool.ntp.org";
static char timezoneRule[96] = "EET-2EEST,M3.5.0/3,M10.5.0/4";
static bool ntpStarted = false;
static float pressureTrendBaseline = 0.0f;
static time_t pressureTrendTimestamp = 0;
static bool pressureTrendBaselineSet = false, pressureTrendReady = false;
static int8_t pressureTrendDirection = 0;
static constexpr uint32_t PRESSURE_TREND_WINDOW_SECONDS = 3 * 60 * 60;
static constexpr float PRESSURE_TREND_STABLE_BAND_MMHG = 0.5f;

// Fill these in to connect directly to Wi-Fi without using the setup AP.
static constexpr char WIFI_SSID[] = "";
static constexpr char WIFI_PASSWORD[] = "";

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

static void lcdFlushLogicalRect(uint16_t lx1,uint16_t ly1,uint16_t lx2,uint16_t ly2) {
  const uint16_t px1=ly1, px2=ly2;
  const uint16_t py1=W-1-lx2, py2=W-1-lx1;
  setWindow(px1,py1,px2,py2);
  uint8_t line[H*2];
  const size_t bytes=(size_t)(px2-px1+1)*2;
  SPI.beginTransaction(lcdSPI);
  digitalWrite(PIN_CS,LOW);
  digitalWrite(PIN_DC,LOW); SPI.transfer(0x2C);
  digitalWrite(PIN_DC,HIGH);
  for(int py=py1;py<=py2;++py) {
    const int logicalX=W-1-py;
    for(int px=px1;px<=px2;++px) {
      const uint16_t c=fb[(size_t)px*W+logicalX];
      line[(px-px1)*2]=c>>8;
      line[(px-px1)*2+1]=c&0xFF;
    }
    SPI.transferBytes(line,nullptr,bytes);
  }
  digitalWrite(PIN_CS,HIGH);
  SPI.endTransaction();
}

// Shared text measurement helpers.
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

// ---------------------- Symmetric weather station dashboard ----------------------
// Demo values are isolated here for later MQTT replacement.
struct ClimateSnapshot {
  char temperature[10];
  char humidity[8];
  char absoluteHumidity[16];
};

struct DashboardData {
  ClimateSnapshot outside;
  ClimateSnapshot inside;
  char pressure[16];
};

// Demo values are kept in one mutable data model. An MQTT callback can update
// these buffers later without coupling message parsing to the display code.
static DashboardData dashboardData = {
  {"--", "--", "-- g/m3"},
  {"--", "--", "-- g/m3"},
  "-- mmHg"
};

static constexpr uint16_t PAGE = 0x0023;
static constexpr uint16_t PANEL = 0x18C5;
static constexpr uint16_t CELL = 0x294A;
static constexpr uint16_t INK = 0xF7DE;
static constexpr uint16_t MUTED = 0x9D15;
static constexpr uint16_t OUT_ACCENT = 0x5DFF;
static constexpr uint16_t IN_ACCENT = 0xFEA0;

static constexpr int TEMP_SCALE_NUM = 6;
static constexpr int TEMP_SCALE_DEN = 5;

static int scaleTempPixel(int value) {
  return (value * TEMP_SCALE_NUM) / TEMP_SCALE_DEN;
}

// Scale the regular 24pt GFX glyphs slightly without switching to a bold face.
static void drawScaledTemperatureText(const char *text, int x, int baseline,
                                      const GFXfont *font, uint16_t color) {
  const uint16_t first = pgm_read_word(&font->first);
  const uint16_t last = pgm_read_word(&font->last);
  const GFXglyph *glyphs =
      static_cast<const GFXglyph *>(pgm_read_ptr(&font->glyph));
  const uint8_t *bitmap =
      static_cast<const uint8_t *>(pgm_read_ptr(&font->bitmap));

  int penX = 0;
  for (const char *ch = text; *ch; ++ch) {
    const uint8_t code = static_cast<uint8_t>(*ch);
    if (code < first || code > last) continue;

    const uint16_t glyphIndex = code - first;
    const uint16_t bitmapOffset =
        pgm_read_word(&glyphs[glyphIndex].bitmapOffset);
    const uint8_t glyphW = pgm_read_byte(&glyphs[glyphIndex].width);
    const uint8_t glyphH = pgm_read_byte(&glyphs[glyphIndex].height);
    const uint8_t xAdvance = pgm_read_byte(&glyphs[glyphIndex].xAdvance);
    const int8_t xOffset =
        static_cast<int8_t>(pgm_read_byte(&glyphs[glyphIndex].xOffset));
    const int8_t yOffset =
        static_cast<int8_t>(pgm_read_byte(&glyphs[glyphIndex].yOffset));

    uint16_t byteOffset = bitmapOffset;
    uint8_t bits = 0;
    uint8_t bitsLeft = 0;
    for (uint8_t row = 0; row < glyphH; ++row) {
      for (uint8_t col = 0; col < glyphW; ++col) {
        if (!bitsLeft) {
          bits = pgm_read_byte(&bitmap[byteOffset++]);
          bitsLeft = 8;
        }
        const bool set = bits & 0x80;
        bits <<= 1;
        --bitsLeft;
        if (!set) continue;

        const int sx = penX + xOffset + col;
        const int sy = yOffset + row;
        const int dx = scaleTempPixel(sx);
        const int dy = scaleTempPixel(sy);
        const int dw = scaleTempPixel(sx + 1) - dx;
        const int dh = scaleTempPixel(sy + 1) - dy;
        gfx.fillRect(x + dx, baseline + dy, dw, dh, color);
      }
    }
    penX += xAdvance;
  }
}

static void drawStationTemperature(int rightEdgeX, const char *temperature,
                                   uint16_t accent) {
  const TextMetrics temp = measureText(temperature, &FreeSans24pt7b);
  const TextMetrics c = measureText("C", &FreeSans18pt7b);
  const int scaledWidth = scaleTempPixel(temp.width);
  const int scaledXOffset = scaleTempPixel(temp.xOffset);
  const int groupWidth = scaledWidth + 13 + c.width;
  const int baseline = 50;
  const int cursorX = rightEdgeX - groupWidth - scaledXOffset;

  drawScaledTemperatureText(temperature, cursorX, baseline,
                            &FreeSans24pt7b, accent);

  const int degreeX = cursorX + scaledXOffset + scaledWidth + 7;
  gfx.fillCircle(degreeX, baseline - 23, 4, accent);
  gfx.setFont(&FreeSans18pt7b);
  gfx.setTextColor(accent);
  gfx.setCursor(degreeX + 6, baseline);
  gfx.print("C");
  gfx.setFont();
}

static void drawStationMetricCell(int x, int y, int width,
                                  const char *label, const char *value,
                                  uint16_t valueColor) {
  gfx.fillRoundRect(x, y, width, 51, 6, CELL);
  drawTextAtCenter(x + width / 2, y + 17, label, &FreeSans9pt7b, MUTED);

  // Fit longer MQTT readings, such as "22.2 g/m3", inside the value cell.
  const TextMetrics valueMetrics = measureText(value, &FreeSans12pt7b);
  const GFXfont *valueFont = (valueMetrics.width <= width - 12)
                                 ? &FreeSans12pt7b
                                 : &FreeSans9pt7b;
  drawTextAtCenter(x + width / 2, y + 42, value, valueFont, valueColor);
}

static void drawStationZone(int x, const char *heading,
                            const ClimateSnapshot &data, uint16_t accent) {
  constexpr int ZONE_W = 200;
  gfx.fillRoundRect(x, 5, ZONE_W, 108, 11, PANEL);

  // Short section tag at the upper left; temperature sits slightly right.
  gfx.setFont(&FreeSans9pt7b);
  gfx.setTextColor(accent);
  gfx.setCursor(x + 13, 20);
  gfx.print(heading);
  gfx.setFont();
  drawStationTemperature(x + ZONE_W - 6, data.temperature, accent);

  // Shared height and baseline; the absolute humidity cell gets more width.
  drawStationMetricCell(x + 8, 62, 74, "RH", data.humidity, accent);
  drawStationMetricCell(x + 90, 62, 102, "ABS. HUM.",
                        data.absoluteHumidity, accent);
}

static void drawPressureTrend(int x,int y,uint16_t color,int8_t direction) {
  if(direction>0) {
    gfx.drawLine(x,y+6,x,y-6,color);
    gfx.drawLine(x,y-6,x-4,y-2,color); gfx.drawLine(x,y-6,x+4,y-2,color);
  } else if(direction<0) {
    gfx.drawLine(x,y-6,x,y+6,color);
    gfx.drawLine(x,y+6,x-4,y+2,color); gfx.drawLine(x,y+6,x+4,y+2,color);
  } else {
    gfx.drawLine(x-6,y,x+6,y,color);
    gfx.drawLine(x+6,y,x+2,y-4,color); gfx.drawLine(x+6,y,x+2,y+4,color);
  }
}
static void drawWifiIcon(int cx,int cy,uint16_t color,uint8_t dotRadius) {
  gfx.drawLine(cx-8,cy-3,cx-5,cy-6,color); gfx.drawLine(cx-5,cy-6,cx,cy-8,color);
  gfx.drawLine(cx,cy-8,cx+5,cy-6,color); gfx.drawLine(cx+5,cy-6,cx+8,cy-3,color);
  gfx.drawLine(cx-5,cy,cx-3,cy-2,color); gfx.drawLine(cx-3,cy-2,cx,cy-3,color);
  gfx.drawLine(cx,cy-3,cx+3,cy-2,color); gfx.drawLine(cx+3,cy-2,cx+5,cy,color);
  gfx.drawLine(cx-2,cy+2,cx,cy+1,color); gfx.drawLine(cx,cy+1,cx+2,cy+2,color);
  gfx.fillCircle(cx,cy+5,dotRadius,color);
}
static void drawStationPressure() {
  gfx.fillRoundRect(8, 118, 412, 20, 7, PANEL);
  const TextMetrics label = measureText("PRESSURE", &FreeSans9pt7b);
  const TextMetrics value = measureText(dashboardData.pressure, &FreeSans12pt7b);
  constexpr int GAP = 7;
  const int groupWidth = label.width + GAP + value.width;
  const int groupLeft = W / 2 - groupWidth / 2;

  gfx.setFont(&FreeSans9pt7b);
  gfx.setTextColor(MUTED);
  gfx.setCursor(groupLeft - label.xOffset, 133);
  gfx.print("PRESSURE");
  gfx.setFont(&FreeSans12pt7b);
  gfx.setTextColor(INK);
  gfx.setCursor(groupLeft + label.width + GAP - value.xOffset, 133);
  gfx.print(dashboardData.pressure);
  gfx.setFont();
  const uint16_t statusColor=(WiFi.status()==WL_CONNECTED)
      ? (mqtt.connected()?0x07E0:0xFFE0) : 0xF800;
  drawPressureTrend(groupLeft-12,128,pressureTrendReady?INK:MUTED,pressureTrendDirection);
  const uint8_t pulseRadii[4]={1,2,3,2};
  drawWifiIcon(405,128,statusColor,pulseRadii[(millis()/220)%4]);
}

static void drawDashboardReadings() {
  gfx.fillScreen(PAGE);
  drawStationZone(8, "OUT", dashboardData.outside, OUT_ACCENT);
  drawStationZone(220, "IN", dashboardData.inside, IN_ACCENT);
  drawStationPressure();
}

static void drawDashboard() {
  drawDashboardReadings();
  lcdFlush();
}


static String htmlEscape(const String &s) {
  String o; o.reserve(s.length());
  for(char c:s){if(c=='&')o+="&amp;";else if(c=='<')o+="&lt;";else if(c=='>')o+="&gt;";else if(c=='"')o+="&quot;";else o+=c;}
  return o;
}
static uint16_t parseTimeField(const String &value,uint16_t fallback) {
  if(value.length()<5) return fallback;
  int hour=value.substring(0,2).toInt(), minute=value.substring(3,5).toInt();
  if(hour<0||hour>23||minute<0||minute>59) return fallback;
  return (uint16_t)(hour*60+minute);
}
static String formatTimeField(uint16_t value) {
  char text[6]; snprintf(text,sizeof(text),"%02d:%02d",(int)(value/60),(int)(value%60)); return String(text);
}
static void savePressureTrendState() {
  prefs.begin("nv3007",false);
  prefs.putFloat("trend_p",pressureTrendBaseline);
  prefs.putULong64("trend_t",(uint64_t)pressureTrendTimestamp);
  prefs.putBool("trend_b",pressureTrendBaselineSet);
  prefs.putBool("trend_r",pressureTrendReady);
  prefs.putInt("trend_d",pressureTrendDirection);
  prefs.end();
}
static void updatePressureTrend(float pressure) {
  const time_t now=time(nullptr);
  if(now<1704067200) return; // Wait until NTP has supplied a valid clock.
  if(!pressureTrendBaselineSet || now<pressureTrendTimestamp) {
    pressureTrendBaseline=pressure;
    pressureTrendTimestamp=now;
    pressureTrendBaselineSet=true;
    pressureTrendReady=false;
    pressureTrendDirection=0;
    savePressureTrendState();
    return;
  }
  if((uint32_t)(now-pressureTrendTimestamp)<PRESSURE_TREND_WINDOW_SECONDS) return;
  const float delta=pressure-pressureTrendBaseline;
  pressureTrendDirection=delta>PRESSURE_TREND_STABLE_BAND_MMHG?1:
                         delta< -PRESSURE_TREND_STABLE_BAND_MMHG?-1:0;
  pressureTrendReady=true;
  pressureTrendBaseline=pressure;
  pressureTrendTimestamp=now;
  savePressureTrendState();
}
static void beginNtpSync() {
  if(WiFi.status()!=WL_CONNECTED) { ntpStarted=false; return; }
  configTzTime(timezoneRule,ntpServer);
  ntpStarted=true;
}
static void applyScheduledBrightness() {
  uint8_t target=dayBrightness;
  time_t now=time(nullptr);
  if(now>1704067200) {
    struct tm localTime;
    if(localtime_r(&now,&localTime)) {
      uint16_t current=(uint16_t)(localTime.tm_hour*60+localTime.tm_min);
      bool night=(nightStartMinute<nightEndMinute)
        ? (current>=nightStartMinute&&current<nightEndMinute)
        : (current>=nightStartMinute||current<nightEndMinute);
      if(night) target=nightBrightness;
    }
  }
  if(target!=appliedBrightness) {
    analogWrite(PIN_BL,target);
    appliedBrightness=target;
  }
}
static void page() {
  String h=F("<!doctype html><html lang='uk'><meta charset='utf-8'><meta name='viewport' content='width=device-width,initial-scale=1'><title>NV3007 setup</title><style>body{font:16px system-ui;background:#101820;color:#eef;margin:0;padding:24px}main{max-width:520px;margin:auto;background:#1c2a35;padding:24px;border-radius:16px}label{display:block;margin:14px 0 5px}input{box-sizing:border-box;width:100%;padding:12px;border-radius:8px;border:1px solid #526575;background:#101820;color:#fff}input[type=range]{padding:0}button{margin-top:22px;padding:12px 20px;background:#20b8a6;border:0;border-radius:8px;font-weight:bold}.hint{color:#b7c5ce;font-size:14px}</style><main><h1>NV3007</h1><p>Wi‑Fi, MQTT, час і підсвітка</p><form name='settings' method='post' action='/save'><label>Wi‑Fi мережа</label><input name='ssid' required><label>Пароль Wi‑Fi (порожнє поле не змінює пароль)</label><input name='wifi' type='password'><label>MQTT сервер або IP</label><input name='host' required><label>Порт</label><input name='port' type='number' value='1883'><label>Топік кімнатного датчика</label><input name='topic' required placeholder='/room/tempsensor'><label>Топік вуличного датчика</label><input name='outside_topic' required value='/sensoroutside'><label>MQTT користувач</label><input name='user'><label>MQTT пароль (порожнє поле не змінює пароль)</label><input name='pass' type='password'><label>NTP сервер</label><input name='ntp' value='pool.ntp.org'><label>Часовий пояс POSIX (правило літнього часу)</label><input name='tz' value='EET-2EEST,M3.5.0/3,M10.5.0/4'><label>Денна яскравість</label><input name='brightness_day' type='range' min='20' max='255' value='180' onchange='applyBrightness()'><label>Нічна яскравість</label><input name='brightness_night' type='range' min='20' max='255' value='40' onchange='applyBrightness()'><label>Початок нічного режиму</label><input name='night_start' type='time' value='22:00'><label>Кінець нічного режиму</label><input name='night_end' type='time' value='07:00'><button>Зберегти налаштування</button></form><p class='hint'>Яскравість застосовується одразу при відпусканні повзунка. Інші параметри застосуються після збереження та перезапуску.</p></main><script>function applyBrightness(){const f=document.forms.settings;fetch('/brightness?day='+f.brightness_day.value+'&night='+f.brightness_night.value)}</script></html>");
  prefs.begin("nv3007",true);
  String ssid=prefs.getString("ssid",""),host=prefs.getString("host",""),topic=prefs.getString("topic",""),outsideTopic=prefs.getString("outside_topic","/sensoroutside"),user=prefs.getString("user","");
  uint16_t port=prefs.getUShort("port",1883);
  uint8_t day=prefs.getUChar("brightness_day",180),night=prefs.getUChar("brightness_night",40);
  uint16_t start=prefs.getUShort("night_start",22*60),end=prefs.getUShort("night_end",7*60);
  String ntp=prefs.getString("ntp","pool.ntp.org"),tz=prefs.getString("tz","EET-2EEST,M3.5.0/3,M10.5.0/4");
  prefs.end();
  h.replace("name='ssid' required","name='ssid' value='"+htmlEscape(ssid)+"' required");
  h.replace("name='host' required","name='host' value='"+htmlEscape(host)+"' required");
  h.replace("name='topic' required","name='topic' value='"+htmlEscape(topic)+"' required");
  h.replace("name='outside_topic' required value='/sensoroutside'","name='outside_topic' value='"+htmlEscape(outsideTopic)+"' required");
  h.replace("name='user'","name='user' value='"+htmlEscape(user)+"'");
  h.replace("name='port' type='number' value='1883'","name='port' type='number' value='"+String(port)+"'");
  h.replace("name='ntp' value='pool.ntp.org'","name='ntp' value='"+htmlEscape(ntp)+"'");
  h.replace("name='tz' value='EET-2EEST,M3.5.0/3,M10.5.0/4'","name='tz' value='"+htmlEscape(tz)+"'");
  h.replace("name='brightness_day' type='range' min='20' max='255' value='180'","name='brightness_day' type='range' min='20' max='255' value='"+String(day)+"'");
  h.replace("name='brightness_night' type='range' min='20' max='255' value='40'","name='brightness_night' type='range' min='20' max='255' value='"+String(night)+"'");
  h.replace("name='night_start' type='time' value='22:00'","name='night_start' type='time' value='"+formatTimeField(start)+"'");
  h.replace("name='night_end' type='time' value='07:00'","name='night_end' type='time' value='"+formatTimeField(end)+"'");
  web.send(200,"text/html; charset=utf-8",h);
}
static void saveSettings() {
  prefs.begin("nv3007",false);
  prefs.putString("ssid",web.arg("ssid"));
  if(web.arg("wifi").length())prefs.putString("wifi",web.arg("wifi"));
  prefs.putString("host",web.arg("host")); prefs.putString("topic",web.arg("topic"));
  prefs.putString("outside_topic",web.arg("outside_topic"));
  prefs.putString("user",web.arg("user"));
  if(web.arg("pass").length())prefs.putString("pass",web.arg("pass"));
  prefs.putUShort("port",(uint16_t)web.arg("port").toInt());
  prefs.putString("ntp",web.arg("ntp"));
  prefs.putString("tz",web.arg("tz"));
  prefs.putUChar("brightness_day",(uint8_t)constrain(web.arg("brightness_day").toInt(),20,255));
  prefs.putUChar("brightness_night",(uint8_t)constrain(web.arg("brightness_night").toInt(),20,255));
  prefs.putUShort("night_start",parseTimeField(web.arg("night_start"),22*60));
  prefs.putUShort("night_end",parseTimeField(web.arg("night_end"),7*60));
  prefs.end();
  web.send(200,"text/html; charset=utf-8","<meta charset='utf-8'><p>Збережено. Перезапуск…</p>");
  delay(700); ESP.restart();
}
static void updateBrightnessLive() {
  if(web.hasArg("day")) dayBrightness=(uint8_t)constrain(web.arg("day").toInt(),20,255);
  if(web.hasArg("night")) nightBrightness=(uint8_t)constrain(web.arg("night").toInt(),20,255);
  prefs.begin("nv3007",false);
  prefs.putUChar("brightness_day",dayBrightness);
  prefs.putUChar("brightness_night",nightBrightness);
  prefs.end();
  applyScheduledBrightness();
  web.send(200,"text/plain","OK");
}
static void startWeb() {
  web.on("/",HTTP_GET,page); web.on("/save",HTTP_POST,saveSettings);
  web.on("/brightness",HTTP_GET,updateBrightnessLive);
  web.onNotFound([](){web.sendHeader("Location","/",true);web.send(302,"text/plain","");});
  web.begin();
}
static void loadSettings() {
  prefs.begin("nv3007",true);
  String host=prefs.getString("host",""),topic=prefs.getString("topic","");
  String outsideTopic=prefs.getString("outside_topic","/sensoroutside");
  String user=prefs.getString("user",""),pass=prefs.getString("pass","");
  String ntp=prefs.getString("ntp","pool.ntp.org"),tz=prefs.getString("tz","EET-2EEST,M3.5.0/3,M10.5.0/4");
  String ssid=prefs.getString("ssid",""),wifi=prefs.getString("wifi","");
  dayBrightness=prefs.getUChar("brightness_day",180);
  nightBrightness=prefs.getUChar("brightness_night",40);
  nightStartMinute=prefs.getUShort("night_start",22*60);
  nightEndMinute=prefs.getUShort("night_end",7*60);
  pressureTrendBaseline=prefs.getFloat("trend_p",0.0f);
  pressureTrendTimestamp=(time_t)prefs.getULong64("trend_t",0);
  pressureTrendBaselineSet=prefs.getBool("trend_b",false);
  pressureTrendReady=prefs.getBool("trend_r",false);
  pressureTrendDirection=(int8_t)prefs.getInt("trend_d",0);
  strlcpy(ntpServer,ntp.c_str(),sizeof(ntpServer));
  strlcpy(timezoneRule,tz.c_str(),sizeof(timezoneRule));
  if(WIFI_SSID[0]) { ssid=WIFI_SSID; wifi=WIFI_PASSWORD; }
  mqttPort=prefs.getUShort("port",1883); prefs.end();
  strlcpy(mqttHost,host.c_str(),sizeof(mqttHost)); strlcpy(mqttTopic,topic.c_str(),sizeof(mqttTopic));
  strlcpy(mqttOutsideTopic,outsideTopic.c_str(),sizeof(mqttOutsideTopic));
  strlcpy(mqttUser,user.c_str(),sizeof(mqttUser)); strlcpy(mqttPass,pass.c_str(),sizeof(mqttPass));
  wifiConfigured=!ssid.isEmpty();
  WiFi.mode(WIFI_STA);
  WiFi.setAutoReconnect(true);
  WiFi.setTxPower(WIFI_POWER_17dBm);
  if(wifiConfigured) {
    // Start Wi-Fi asynchronously so web setup and display animation are not held
    // behind a 20-second connection wait during boot.
    WiFi.begin(ssid.c_str(),wifi.c_str());
  }
  if(WiFi.status()==WL_CONNECTED)
    Serial.printf("Wi-Fi connected: %s\n",WiFi.localIP().toString().c_str());
  else
    Serial.println("Wi-Fi not connected");
  appliedBrightness=255;
  applyScheduledBrightness();
  if(WiFi.status()==WL_CONNECTED) beginNtpSync();
  startWeb();
  mqtt.setServer(mqttHost,mqttPort);
}
static float readNumber(JsonVariantConst obj,const char *key,const char *fallbackKey=nullptr) {
  if(obj[key].is<float>()) return obj[key].as<float>();
  if(fallbackKey && obj[fallbackKey].is<float>()) return obj[fallbackKey].as<float>();
  return NAN;
}
static float calculateAbsoluteHumidity(float temperatureC,float humidityPct) {
  if(!isfinite(temperatureC)||!isfinite(humidityPct)||temperatureC<=-243.0f)return NAN;
  const float vaporPressure=6.112f*expf((17.67f*temperatureC)/(temperatureC+243.5f))*(humidityPct/100.0f);
  return 216.7f*vaporPressure/(temperatureC+273.15f);
}
static void mqttMessage(char *topic,uint8_t *payload,unsigned int length) {
  JsonDocument doc;
  if(deserializeJson(doc,payload,length)) return;
  JsonVariantConst v=doc.as<JsonVariantConst>();
  if(strcmp(topic,mqttTopic)==0) {
    const float temp=readNumber(v,"temp","temp_aht_c");
    const float hum=readNumber(v,"hum","humidity_pct");
    const float press=readNumber(v,"press","pressure_mmhg");
    if(!isfinite(temp)||!isfinite(hum)||!isfinite(press)) return;
    float absHum=readNumber(v,"abs_humidity_gm3");
    if(!isfinite(absHum)) absHum=calculateAbsoluteHumidity(temp,hum);
    snprintf(dashboardData.inside.temperature,sizeof(dashboardData.inside.temperature),"%.1f",temp);
    snprintf(dashboardData.inside.humidity,sizeof(dashboardData.inside.humidity),"%.0f%%",hum);
    snprintf(dashboardData.inside.absoluteHumidity,sizeof(dashboardData.inside.absoluteHumidity),"%.1f g/m3",absHum);
    snprintf(dashboardData.pressure,sizeof(dashboardData.pressure),"%.1f mmHg",press);
    updatePressureTrend(press);
    haveReading=true;
  } else if(strcmp(topic,mqttOutsideTopic)==0) {
    const float temp=readNumber(v,"temp","out_temp_c");
    const float hum=readNumber(v,"hum","out_humidity_pct");
    if(!isfinite(temp)||!isfinite(hum)) return;
    float absHum=calculateAbsoluteHumidity(temp,hum);
    snprintf(dashboardData.outside.temperature,sizeof(dashboardData.outside.temperature),"%.1f",temp);
    snprintf(dashboardData.outside.humidity,sizeof(dashboardData.outside.humidity),"%.0f%%",hum);
    snprintf(dashboardData.outside.absoluteHumidity,sizeof(dashboardData.outside.absoluteHumidity),"%.1f g/m3",absHum);
    haveReading=true;
  }
}
static void ensureMqtt() {
  if(WiFi.status()!=WL_CONNECTED||!mqttHost[0]||!mqttTopic[0]||mqtt.connected())return;
  String id="nv3007-"+String((uint32_t)ESP.getEfuseMac(),HEX);
  bool connected=mqttUser[0]?mqtt.connect(id.c_str(),mqttUser,mqttPass):mqtt.connect(id.c_str());
  if(connected) {
    mqtt.subscribe(mqttTopic);
    if(mqttOutsideTopic[0]&&strcmp(mqttOutsideTopic,mqttTopic)!=0) mqtt.subscribe(mqttOutsideTopic);
  }
}

void setup() {
  Serial.begin(115200);
  delay(1500); // Give native USB CDC time to enumerate before boot diagnostics.

  pinMode(PIN_CS, OUTPUT);
  pinMode(PIN_DC, OUTPUT);
  pinMode(PIN_RST, OUTPUT);
  pinMode(PIN_BL, OUTPUT);
  digitalWrite(PIN_CS, HIGH);
  digitalWrite(PIN_DC, HIGH);
  digitalWrite(PIN_BL, HIGH);

  SPI.begin(PIN_SCK, -1, PIN_MOSI, PIN_CS);
  lcdInit();

  loadSettings();
  mqtt.setBufferSize(1024);
  mqtt.setKeepAlive(30);
  mqtt.setSocketTimeout(2); // Limit waits for MQTT packets; the default is 15 seconds.
  mqtt.setCallback(mqttMessage);
  drawDashboard();
}

void loop() {
  web.handleClient();
  static uint32_t nextMqttAttempt=0,lastWifiAttempt=0,redrawAt=0;
  static uint32_t mqttRetryDelay=3000;
  static uint8_t previousWifiFrame=255;
  if(WiFi.status()!=WL_CONNECTED) {
    ntpStarted=false;
    if(wifiConfigured&&millis()-lastWifiAttempt>=15000){lastWifiAttempt=millis();WiFi.reconnect();}
  } else if(!ntpStarted) beginNtpSync();
  if(mqtt.connected()) mqttRetryDelay=3000;
  else if((int32_t)(millis()-nextMqttAttempt)>=0) {
    ensureMqtt();
    if(mqtt.connected()) {mqttRetryDelay=3000;nextMqttAttempt=millis()+1000;}
    else {
      nextMqttAttempt=millis()+mqttRetryDelay;
      mqttRetryDelay=mqttRetryDelay<15000?mqttRetryDelay*2:30000;
    }
  }
  mqtt.loop();
  const bool wifiNow=WiFi.status()==WL_CONNECTED;
  const bool mqttNow=wifiNow&&mqtt.connected();
  if(wifiNow!=previousDisplayWifi||mqttNow!=previousDisplayMqtt) {
    previousDisplayWifi=wifiNow; previousDisplayMqtt=mqttNow;
    drawDashboard(); redrawAt=millis();
  }
  static uint32_t clockCheckAt=0;
  if(millis()-clockCheckAt>=1000){clockCheckAt=millis();applyScheduledBrightness();}
  if(haveReading&&millis()-redrawAt>=5000){drawDashboard();redrawAt=millis();}
  const uint8_t frame=(millis()/220)%4;
  if(frame!=previousWifiFrame) {
    previousWifiFrame=frame;
    const uint8_t radii[4]={1,2,3,2};
    const uint16_t color=wifiNow?(mqttNow?0x07E0:0xFFE0):0xF800;
    gfx.fillRect(396,119,19,19,PANEL);
    drawWifiIcon(405,128,color,radii[frame]);
    lcdFlushLogicalRect(396,119,414,137);
  }
  delay(5);
}
