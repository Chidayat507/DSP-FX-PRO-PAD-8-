#include <Arduino.h>
#include <WiFi.h>
#include <WebServer.h>
#include <Preferences.h>
#include <LovyanGFX.hpp>
#include "driver/i2s_std.h"

// ===== PINOUT FINAL ESP32-S3-DEVKITC-1-N16R8 =====
#define PIN_TFT_MOSI   11
#define PIN_TFT_SCLK   12
#define PIN_TFT_CS     10
#define PIN_TFT_DC      9
#define PIN_TFT_RST    14
#define PIN_TFT_BL     13

#define PIN_ENC1_A      4
#define PIN_ENC1_B      5
#define PIN_ENC1_SW     6

#define PIN_ENC2_A      7
#define PIN_ENC2_B     15
#define PIN_ENC2_SW    16

#define PIN_BTN_PREV   17
#define PIN_BTN_BYPASS 18
#define PIN_BTN_NEXT    8
#define PIN_BTN_MODE    0   // Tombol BOOT onboard DevKitC-1

// S0..S2 dipakai paralel oleh CD4051 Potensio & CD4051 Drum Pad (GPIO 19/20 kosong untuk USB OTG)
#define PIN_MUX_S0     39
#define PIN_MUX_S1     40
#define PIN_MUX_S2     41
#define PIN_MUX_SIG     1   // ADC1_CH0 (Potensio)

#define PIN_PAD_MUX_S0 39
#define PIN_PAD_MUX_S1 40
#define PIN_PAD_MUX_S2 41
#define PIN_PAD_SIG     2   // ADC1_CH1 (8 Piezo Pad)

// I2S Audio Penuh (PCM1808 + PCM5102A)
#define PIN_I2S_BCLK   42
#define PIN_I2S_WS     47
#define PIN_I2S_DOUT   21
#define PIN_I2S_DIN     3

#define PAD_MASK_MS          35
#define PAD_CROSSTALK_MS     18
#define PAD_CROSSTALK_RATIO  0.65f
#define BTN_DEBOUNCE_MS      220
#define NVS_SAVE_DELAY_MS    2500

static const char MONITOR_HTML[] PROGMEM = R"HTML(
<!doctype html><html><head><meta charset="utf-8"><meta name="viewport" content="width=device-width,initial-scale=1">
<title>SKY DSP S3 ULTRA</title>
<style>body{font-family:sans-serif;background:#080c14;color:#e6edf3;margin:12px}
.row{display:flex;gap:8px;flex-wrap:wrap;margin:8px 0}button{padding:10px 14px;border:0;border-radius:8px;background:#19e7ff;color:#061018;font-weight:700}
pre{background:#101828;padding:10px;border-radius:8px;overflow:auto}</style></head>
<body><h3>SKY DSP S3 ULTRA MONITOR</h3>
<div class="row">
<button onclick="act('prev')">PREV</button><button onclick="act('bypass')">BYPASS/OK</button>
<button onclick="act('next')">NEXT</button><button onclick="act('mode')">MODE</button>
<button onclick="act('home')">HOME</button><button onclick="act('enc1_click')">ENC1</button>
<button onclick="act('toggle_kb')">KB</button>
</div><pre id="out">Loading...</pre>
<script>
async function act(c){const r=await fetch('/api/action?cmd='+c);document.getElementById('out').textContent=JSON.stringify(await r.json(),null,2);}
async function poll(){try{const r=await fetch('/api/state');document.getElementById('out').textContent=JSON.stringify(await r.json(),null,2);}catch(e){}}
poll();setInterval(poll,1000);
</script></body></html>
)HTML";

class LGFX_DSP : public lgfx::LGFX_Device {
  lgfx::Panel_ILI9341 _panel;
  lgfx::Bus_SPI       _bus;
  lgfx::Light_PWM     _light;
public:
  LGFX_DSP() {
    auto b = _bus.config();
    b.spi_host = SPI2_HOST; b.spi_mode = 0; b.freq_write = 40000000;
    b.freq_read = 16000000; b.spi_3wire = true; b.use_lock = true;
    b.dma_channel = SPI_DMA_CH_AUTO; b.pin_sclk = PIN_TFT_SCLK;
    b.pin_mosi = PIN_TFT_MOSI; b.pin_miso = -1; b.pin_dc = PIN_TFT_DC;
    _bus.config(b); _panel.setBus(&_bus);

    auto p = _panel.config();
    p.pin_cs = PIN_TFT_CS; p.pin_rst = PIN_TFT_RST;
    p.panel_width = 240; p.panel_height = 320; p.offset_rotation = 1;
    _panel.config(p);

    auto l = _light.config();
    l.pin_bl = PIN_TFT_BL; l.invert = false; l.freq = 44100; l.pwm_channel = 7;
    _light.config(l); _panel.setLight(&_light); setPanel(&_panel);
  }
};

struct DebouncedBtn {
  uint8_t pin, lastStable, lastRaw;
  unsigned long lastChange, lastFire;
};

LGFX_DSP tft;
LGFX_Sprite frame(&tft);
bool spriteReady = false;
WebServer server(80);
Preferences prefs;
i2s_chan_handle_t tx_chan = nullptr;
i2s_chan_handle_t rx_chan = nullptr;

enum AppId {
  APP_HOME = 0, APP_GUITAR_FX, APP_DLMS, APP_KARAOKE, APP_DRUM,
  APP_MEDIA, APP_YOUTUBE, APP_WHATSAPP, APP_BROWSER, APP_SPORTIFY,
  APP_FILE_MGR, APP_TERMUX, APP_SETTINGS
};

const char* APP_NAME[13] = {
  "HOME", "GUITAR FX", "DLMS", "KARAOKE", "DRUM 8",
  "MEDIA", "YOUTUBE", "WHATSAPP", "BROWSER", "SPORTIFY",
  "FILE MGR", "TERMUX", "SETTINGS"
};

int app = APP_HOME, homeSel = 1, listSel = 0, preset = 0, padSel = 0, track = 1;
int paramSel = 0, paramVal[6] = {78, 58, 52, 64, 40, 32};
int potHist[6][4] = {0}, potHistIdx = 0;
int padVol[8] = {110, 105, 95, 100, 100, 96, 94, 92};
int padSens[8] = {70, 75, 80, 72, 72, 78, 76, 74};
unsigned long padLastHit[8] = {0};
int padPeak[8] = {0};

bool enc1Atur = false, enc2Sens = false, bypass = false, muted = false, kbOpen = false;
bool nvsDirty = false;
unsigned long nvsDirtyAt = 0;
char lastKey = 0;
String query = "", toast = "READY";
unsigned long toastUntil = 0;
bool dirty = true;

volatile int d1 = 0, d2 = 0;
volatile uint8_t last1 = 0, last2 = 0;

DebouncedBtn btnPrev   = {PIN_BTN_PREV,   HIGH, HIGH, 0, 0};
DebouncedBtn btnBypass = {PIN_BTN_BYPASS, HIGH, HIGH, 0, 0};
DebouncedBtn btnNext   = {PIN_BTN_NEXT,   HIGH, HIGH, 0, 0};
DebouncedBtn btnMode   = {PIN_BTN_MODE,   HIGH, HIGH, 0, 0};
DebouncedBtn btnEnc1Sw = {PIN_ENC1_SW,    HIGH, HIGH, 0, 0};
DebouncedBtn btnEnc2Sw = {PIN_ENC2_SW,    HIGH, HIGH, 0, 0};

void markNvsDirty() { nvsDirty = true; nvsDirtyAt = millis(); }

void loadPrefs() {
  prefs.begin("skydsp", true);
  preset = prefs.getInt("preset", 0);
  track  = prefs.getInt("track", 1);
  bypass = prefs.getBool("bypass", false);
  muted  = prefs.getBool("muted", false);
  prefs.getBytes("pots", paramVal, sizeof(paramVal));
  prefs.getBytes("pvol", padVol, sizeof(padVol));
  prefs.getBytes("psen", padSens, sizeof(padSens));
  prefs.end();
}

void flushPrefsIfDue(unsigned long now) {
  if (!nvsDirty || (now - nvsDirtyAt) < NVS_SAVE_DELAY_MS) return;
  nvsDirty = false;
  prefs.begin("skydsp", false);
  prefs.putInt("preset", preset);
  prefs.putInt("track", track);
  prefs.putBool("bypass", bypass);
  prefs.putBool("muted", muted);
  prefs.putBytes("pots", paramVal, sizeof(paramVal));
  prefs.putBytes("pvol", padVol, sizeof(padVol));
  prefs.putBytes("psen", padSens, sizeof(padSens));
  prefs.end();
}

void IRAM_ATTR isrEnc1() {
  uint8_t s = (digitalRead(PIN_ENC1_A) << 1) | digitalRead(PIN_ENC1_B);
  if (s != last1) {
    d1 += ((last1 == 0 && s == 1) || (last1 == 1 && s == 3) || (last1 == 3 && s == 2) || (last1 == 2 && s == 0)) ? 1 : -1;
    last1 = s;
  }
}

void IRAM_ATTR isrEnc2() {
  uint8_t s = (digitalRead(PIN_ENC2_A) << 1) | digitalRead(PIN_ENC2_B);
  if (s != last2) {
    d2 += ((last2 == 0 && s == 1) || (last2 == 1 && s == 3) || (last2 == 3 && s == 2) || (last2 == 2 && s == 0)) ? 1 : -1;
    last2 = s;
  }
}

bool btnPressedEdge(DebouncedBtn& b, unsigned long now) {
  uint8_t raw = digitalRead(b.pin);
  if (raw != b.lastRaw) { b.lastRaw = raw; b.lastChange = now; }
  if ((now - b.lastChange) >= 25 && raw != b.lastStable) {
    b.lastStable = raw;
    if (raw == LOW && (now - b.lastFire) >= BTN_DEBOUNCE_MS) { b.lastFire = now; return true; }
  }
  return false;
}

void setToast(const String& m, uint16_t ms = 1600) {
  toast = m; toastUntil = millis() + ms; dirty = true;
}

String jsonEscape(const String& s) {
  String out = s; out.replace("\\", "\\\\"); out.replace("\"", "\\\""); return out;
}

void audioDspTask(void* arg) {
  int16_t buf[256];
  while (true) {
    size_t readBytes = 0, writtenBytes = 0;
    if (rx_chan && tx_chan && i2s_channel_read(rx_chan, buf, sizeof(buf), &readBytes, 50) == ESP_OK && readBytes > 0) {
      size_t samples = readBytes / sizeof(int16_t);
      if (muted) {
        memset(buf, 0, readBytes);
      } else if (!bypass) {
        float gain = paramVal[0] / 78.0f;
        for (size_t i = 0; i < samples; i++) {
          float s = buf[i] * gain;
          if (s > 32767.0f) s = 32767.0f;
          if (s < -32768.0f) s = -32768.0f;
          buf[i] = (int16_t)s;
        }
      }
      i2s_channel_write(tx_chan, buf, readBytes, &writtenBytes, 50);
    } else {
      vTaskDelay(pdMS_TO_TICKS(5));
    }
  }
}

void initI2S() {
  i2s_chan_config_t chan_cfg = I2S_CHANNEL_DEFAULT_CONFIG(I2S_NUM_0, I2S_ROLE_MASTER);
  chan_cfg.auto_clear = true;
  if (i2s_new_channel(&chan_cfg, &tx_chan, &rx_chan) != ESP_OK) return;

  i2s_std_config_t std_cfg = {
    .clk_cfg  = I2S_STD_CLK_DEFAULT_CONFIG(48000),
    .slot_cfg = I2S_STD_PHILIPS_SLOT_DEFAULT_CONFIG(I2S_DATA_BIT_WIDTH_16BIT, I2S_SLOT_MODE_STEREO),
    .gpio_cfg = {
      .mclk = I2S_GPIO_UNUSED, .bclk = (gpio_num_t)PIN_I2S_BCLK, .ws = (gpio_num_t)PIN_I2S_WS,
      .dout = (gpio_num_t)PIN_I2S_DOUT, .din = (gpio_num_t)PIN_I2S_DIN,
      .invert_flags = { .mclk_inv = false, .bclk_inv = false, .ws_inv = false }
    }
  };
  i2s_channel_init_std_mode(tx_chan, &std_cfg);
  i2s_channel_init_std_mode(rx_chan, &std_cfg);
  i2s_channel_enable(tx_chan);
  i2s_channel_enable(rx_chan);
  xTaskCreatePinnedToCore(audioDspTask, "dsp_i2s", 4096, nullptr, 3, nullptr, 1);
}

int readMuxPotFiltered(int ch) {
  digitalWrite(PIN_MUX_S0, ch & 0x01);
  digitalWrite(PIN_MUX_S1, (ch >> 1) & 0x01);
  digitalWrite(PIN_MUX_S2, (ch >> 2) & 0x01);
  delayMicroseconds(25);

  uint32_t mv = analogReadMilliVolts(PIN_MUX_SIG);
  int val = map(constrain((int)mv, 0, 3150), 0, 3150, 0, 100);
  potHist[ch][potHistIdx] = val;
  int sum = 0;
  for (int i = 0; i < 4; i++) sum += potHist[ch][i];
  int avg = sum / 4;
  if (abs(avg - paramVal[ch]) >= 2) { paramVal[ch] = avg; markNvsDirty(); }
  return paramVal[ch];
}

void sendDrumMidiNote(uint8_t padIdx, uint8_t velocity) {
  Serial.printf("[DRUM] P%d vel=%d sens=%d\n", padIdx + 1, velocity, padSens[padIdx]);
}

void scanDrumPads() {
  static unsigned long lastPadScan = 0;
  unsigned long nowUs = micros();
  if (nowUs - lastPadScan < 250) return;
  lastPadScan = nowUs;

  unsigned long nowMs = millis();
  for (int i = 0; i < 8; i++) {
    digitalWrite(PIN_PAD_MUX_S0, i & 0x01);
    digitalWrite(PIN_PAD_MUX_S1, (i >> 1) & 0x01);
    digitalWrite(PIN_PAD_MUX_S2, (i >> 2) & 0x01);
    delayMicroseconds(18);

    int mv = (int)analogReadMilliVolts(PIN_PAD_SIG);
    int thresh = map(127 - padSens[i], 0, 127, 120, 1200);
    if (mv <= thresh || (nowMs - padLastHit[i]) < PAD_MASK_MS) continue;

    bool crosstalk = false;
    for (int j = 0; j < 8; j++) {
      if (i != j && (nowMs - padLastHit[j]) < PAD_CROSSTALK_MS && mv < (int)(padPeak[j] * PAD_CROSSTALK_RATIO)) {
        crosstalk = true; break;
      }
    }
    if (crosstalk) continue;

    padLastHit[i] = nowMs; padPeak[i] = mv;
    int scaled = (int)((mv - thresh) * (padVol[i] / 100.0f));
    uint8_t vel = (uint8_t)constrain(map(scaled, 0, 2400, 25, 127), 1, 127);
    padSel = i;
    sendDrumMidiNote(i, vel);
    if (app == APP_DRUM) setToast("HIT P" + String(i + 1) + " V" + String(vel), 700);
  }
}

void onPrev() {
  if (app == APP_HOME) { homeSel = (homeSel <= 1) ? 12 : homeSel - 1; setToast(APP_NAME[homeSel]); }
  else if (app == APP_SETTINGS || app == APP_FILE_MGR) { listSel = (listSel <= 0) ? 4 : listSel - 1; setToast("NAIK"); }
  else if (app == APP_SPORTIFY) { track = (track <= 1) ? 12 : track - 1; markNvsDirty(); setToast("PREV TRACK"); }
  else { int maxP = (app == APP_DRUM) ? 20 : 50; preset = (preset <= 0) ? maxP - 1 : preset - 1; markNvsDirty(); setToast("P" + String(preset + 1)); }
}

void onNext() {
  if (app == APP_HOME) { homeSel = (homeSel >= 12) ? 1 : homeSel + 1; setToast(APP_NAME[homeSel]); }
  else if (app == APP_SETTINGS || app == APP_FILE_MGR) { listSel = (listSel >= 4) ? 0 : listSel + 1; setToast("TURUN"); }
  else if (app == APP_SPORTIFY) { track = (track >= 12) ? 1 : track + 1; markNvsDirty(); setToast("NEXT TRACK"); }
  else { int maxP = (app == APP_DRUM) ? 20 : 50; preset = (preset + 1) % maxP; markNvsDirty(); setToast("P" + String(preset + 1)); }
}

void onBypass() {
  if (app == APP_HOME) { app = homeSel; listSel = 0; kbOpen = false; lastKey = 0; setToast("OK: " + String(APP_NAME[app])); }
  else if (app == APP_SETTINGS || app == APP_FILE_MGR) { setToast("OK ITEM #" + String(listSel + 1)); }
  else if (app == APP_SPORTIFY) { muted = !muted; markNvsDirty(); setToast(muted ? "MUTE" : "UNMUTE"); }
  else { bypass = !bypass; markNvsDirty(); setToast(bypass ? "BYPASS ON" : "BYPASS OFF"); }
}

void onEnc1Click() { enc1Atur = !enc1Atur; setToast(enc1Atur ? "ENC1: ATUR" : "ENC1: PILIH"); }
void onEnc1Turn(int step) {
  if (!step) return;
  if (app == APP_HOME) {
    if (!enc1Atur) { int i = (homeSel - 1 + step) % 12; if (i < 0) i += 12; homeSel = i + 1; setToast(APP_NAME[homeSel]); }
    else { paramVal[0] = constrain(paramVal[0] + step * 3, 0, 100); markNvsDirty(); setToast("VOL " + String(paramVal[0])); }
  } else if (app == APP_DRUM) {
    if (!enc1Atur) { padSel = (padSel + step + 8) % 8; setToast("PAD " + String(padSel + 1)); }
    else { padVol[padSel] = constrain(padVol[padSel] + step * 4, 0, 127); markNvsDirty(); setToast("VOL " + String(padVol[padSel])); }
  } else {
    if (!enc1Atur) { paramSel = (paramSel + step + 6) % 6; setToast("PARAM #" + String(paramSel + 1)); }
    else { paramVal[paramSel] = constrain(paramVal[paramSel] + step * 3, 0, 100); markNvsDirty(); setToast("VAL " + String(paramVal[paramSel])); }
  }
}

void onEnc2Click() {
  if (app != APP_DRUM) { setToast("ENC2: KHUSUS APK DRUM"); return; }
  enc2Sens = !enc2Sens; setToast(enc2Sens ? "ENC2: SENS" : "ENC2: PAD");
}
void onEnc2Turn(int step) {
  if (!step) return;
  if (app != APP_DRUM) { setToast("ENC2: KHUSUS APK DRUM"); return; }
  if (!enc2Sens) { padSel = (padSel + step + 8) % 8; setToast("PAD " + String(padSel + 1)); }
  else { padSens[padSel] = constrain(padSens[padSel] + step * 4, 0, 127); markNvsDirty(); setToast("SENS " + String(padSens[padSel])); }
}

void drawBoot() {
  tft.fillScreen(TFT_BLACK); tft.setTextDatum(middle_center); tft.setTextColor(TFT_CYAN, TFT_BLACK);
  tft.setFont(&fonts::FreeSansBold12pt7b); tft.drawString("DSP MULTI FX -PAD 8PRO", 160, 112);
  tft.drawRoundRect(50, 146, 220, 12, 6, TFT_DARKGREY);
  for (int i = 0; i <= 212; i += 14) { tft.fillRoundRect(54, 150, i, 4, 2, TFT_CYAN); delay(35); }
}

String fitText(lgfx::LovyanGFX& g, const String& s, int maxW) {
  if (g.textWidth(s) <= maxW) return s;
  String out = s;
  while (out.length() > 1 && g.textWidth(out + "..") > maxW) out.remove(out.length() - 1);
  return out + "..";
}

void drawAppIcon(lgfx::LovyanGFX& g, int id, int x, int y, bool sel) {
  uint16_t bg = sel ? 0x1A6B : 0x0D16, border = sel ? 0x07FF : 0x218C;
  uint16_t accent = (id == 1) ? 0xF800 : (id == 2) ? 0x07FF : (id == 3) ? 0xF81F :
                    (id == 4) ? 0xFD20 : (id == 5) ? 0x04FF : (id == 6) ? 0xF980 :
                    (id == 7) ? 0x07E0 : (id == 8) ? 0x3C7F : (id == 9) ? 0x07E8 :
                    (id == 10) ? 0xFFE0 : (id == 11) ? 0x841F : 0xBDF7;
  const char* badges[13] = { "", "FX", "EQ", "MC", "P8", "MV", "YT", "WA", "WB", "SP", "FL", "TX", "ST" };
  g.fillRoundRect(x, y, 72, 56, 8, bg); g.drawRoundRect(x, y, 72, 56, 8, border);
  if (sel) g.drawRoundRect(x + 1, y + 1, 70, 54, 7, TFT_WHITE);
  g.fillRoundRect(x + 20, y + 5, 32, 22, 6, accent);
  if (sel) g.drawRoundRect(x + 20, y + 5, 32, 22, 6, TFT_WHITE);
  g.setTextDatum(middle_center); g.setFont(&fonts::Font1); g.setTextColor(TFT_BLACK, accent);
  g.drawString(badges[id], x + 36, y + 16);
  g.setTextColor(sel ? TFT_WHITE : 0xC618, bg); g.drawString(fitText(g, APP_NAME[id], 66), x + 36, y + 43);
}

void drawQwertySprite(lgfx::LovyanGFX& g) {
  const char* keys = "QWERTYUIOPASDFGHJKLZXCVBNM";
  int kw = 28, kh = 19, startY = 122;
  g.fillRoundRect(4, startY - 4, 312, 76, 6, 0x0841); g.drawRoundRect(4, startY - 4, 312, 76, 6, 0x19E7);
  g.setTextDatum(middle_center); g.setFont(&fonts::Font1);
  for (int i = 0; i < 26; i++) {
    int col = i % 10, row = i / 10, x = 8 + col * 31, y = startY + row * 22;
    bool active = (keys[i] == lastKey);
    uint16_t kbg = active ? 0x07FF : 0x2124, kfg = active ? TFT_BLACK : TFT_WHITE;
    g.fillRoundRect(x, y, kw, kh, 3, kbg);
    if (active) { g.drawRoundRect(x, y, kw, kh, 3, TFT_WHITE); g.drawRoundRect(x + 1, y + 1, kw - 2, kh - 2, 2, 0xFD20); }
    g.setTextColor(kfg, kbg); char ch[2] = { keys[i], 0 }; g.drawString(ch, x + kw / 2, y + kh / 2);
  }
  int by = startY + 48;
  g.fillRoundRect(8, by, 46, 19, 3, 0x7800); g.setTextColor(TFT_WHITE, 0x7800); g.drawString("CLR", 31, by + 9);
  g.fillRoundRect(58, by, 56, 19, 3, 0x2945); g.setTextColor(TFT_WHITE, 0x2945); g.drawString("BKSP", 86, by + 9);
  g.fillRoundRect(118, by, 124, 19, 3, 0x10A3); g.drawRoundRect(118, by, 124, 19, 3, 0x07FF);
  g.setTextColor(0x07FF, 0x10A3); g.drawString(query.length() ? fitText(g, query, 116) : "QUERY", 180, by + 9);
  g.fillRoundRect(246, by, 68, 19, 3, 0x04A0); g.setTextColor(TFT_WHITE, 0x04A0); g.drawString("TUTUP", 280, by + 9);
}

void drawLCD() {
  lgfx::LovyanGFX& g = spriteReady ? (lgfx::LovyanGFX&)frame : (lgfx::LovyanGFX&)tft;
  g.fillScreen(0x080C);
  g.fillRect(0, 0, 320, 24, 0x0C30); g.drawFastHLine(0, 24, 320, 0x19E7);
  g.drawFastHLine(0, 25, 320, enc1Atur ? 0xFD20 : 0x07FF);
  g.setTextDatum(middle_left); g.setFont(&fonts::Font2); g.setTextColor(TFT_WHITE, 0x0C30);
  g.drawString(app == APP_HOME ? "HOME" : ("< " + String(APP_NAME[app])), 8, 12);
  g.setTextDatum(middle_right); g.setTextColor(enc1Atur ? 0xFD20 : 0x07FF, 0x0C30);
  g.drawString(enc1Atur ? "ATUR" : "PILIH", 312, 12);

  if (app == APP_HOME) {
    for (int i = 0; i < 12; i++) drawAppIcon(g, i + 1, 10 + (i % 4) * 78, 32 + (i / 4) * 60, homeSel == i + 1);
  } else if (app == APP_GUITAR_FX || app == APP_BROWSER) {
    g.fillRoundRect(8, 31, 244, 24, 6, 0x10A3); g.drawRoundRect(8, 31, 244, 24, 6, 0x2945);
    g.fillRoundRect(258, 31, 54, 24, 6, kbOpen ? 0x07FF : 0x2945);
    g.setTextDatum(middle_left); g.setFont(&fonts::Font2); g.setTextColor(TFT_WHITE, 0x10A3);
    g.drawString(query.length() ? fitText(g, query, 230) : "Cari...", 14, 43);
    g.setTextDatum(middle_center); g.setTextColor(kbOpen ? TFT_BLACK : TFT_WHITE, kbOpen ? 0x07FF : 0x2945);
    g.drawString(kbOpen ? "TUTUP" : "KB", 285, 43);
    if (!kbOpen) {
      g.fillRoundRect(8, 63, 304, 133, 8, 0x0D16); g.drawRoundRect(8, 63, 304, 133, 8, 0x19E7);
      g.setTextDatum(middle_left); g.setFont(&fonts::FreeSansBold9pt7b); g.setTextColor(bypass ? 0xFFE0 : 0x07FF, 0x0D16);
      g.drawString(app == APP_GUITAR_FX ? ("P" + String(preset + 1) + " | " + (bypass ? "BYPASS" : "ACTIVE")) : ("WEB: " + fitText(g, query.length() ? query : "DSP S3", 230)), 18, 92);
      g.setFont(&fonts::Font2); g.setTextColor(0xC618, 0x0D16);
      g.drawString("LVL:" + String(paramVal[0]) + " HI:" + String(paramVal[1]) + " MID:" + String(paramVal[2]) + " LO:" + String(paramVal[3]), 18, 136);
      g.drawString("COMP:" + String(paramVal[4]) + " GATE:" + String(paramVal[5]), 18, 164);
    } else {
      g.setTextDatum(middle_left); g.setFont(&fonts::Font2); g.setTextColor(0x07FF, 0x080C);
      g.drawString(app == APP_GUITAR_FX ? ("P" + String(preset + 1) + " | " + fitText(g, query.length() ? query : "ALL", 210)) : ("WEB: " + fitText(g, query.length() ? query : "DSP S3", 210)), 10, 74);
      drawQwertySprite(g);
    }
  } else if (app == APP_DRUM) {
    for (int i = 0; i < 8; i++) {
      int x = 10 + (i % 4) * 76, y = 33 + (i / 4) * 56; bool sel = (padSel == i);
      g.fillRoundRect(x, y, 70, 48, 7, sel ? 0x2945 : 0x0D16); g.drawRoundRect(x, y, 70, 48, 7, sel ? 0xFD20 : 0x19E7);
      if (sel) g.drawRoundRect(x + 1, y + 1, 68, 46, 6, TFT_WHITE);
      g.setTextDatum(middle_center); g.setFont(&fonts::Font2); g.setTextColor(TFT_WHITE, sel ? 0x2945 : 0x0D16);
      g.drawString("P" + String(i + 1) + " V" + String(padVol[i]), x + 35, y + 16);
      int barW = map(constrain(padVol[i], 0, 127), 0, 127, 0, 54);
      g.fillRoundRect(x + 8, y + 26, 54, 4, 2, 0x10A3);
      g.fillRoundRect(x + 8, y + 26, barW, 4, 2, sel ? 0xFD20 : 0x07FF);
      g.setFont(&fonts::Font1); g.setTextColor(sel ? 0xFD20 : 0xC618, sel ? 0x2945 : 0x0D16);
      g.drawString("S:" + String(padSens[i]), x + 35, y + 39);
    }
    g.setTextDatum(middle_center); g.setFont(&fonts::Font2); g.setTextColor(0xFD20, 0x080C);
    g.drawString(enc2Sens ? "ENC2: SENS" : "ENC2: PAD", 160, 162);
  } else if (app == APP_SETTINGS || app == APP_FILE_MGR) {
    for (int i = 0; i < 5; i++) {
      int y = 32 + i * 31; bool sel = (listSel == i);
      g.fillRoundRect(10, y, 300, 26, 6, sel ? 0x19E7 : 0x0D16);
      if (sel) g.drawRoundRect(10, y, 300, 26, 6, 0x07FF);
      g.setTextDatum(middle_left); g.setFont(&fonts::Font2); g.setTextColor(TFT_WHITE, sel ? 0x19E7 : 0x0D16);
      g.drawString((app == APP_FILE_MGR ? "FILE #" : "SET #") + String(i + 1), 18, y + 13);
    }
  } else {
    g.fillRoundRect(14, 42, 292, 146, 10, 0x0D16); g.drawRoundRect(14, 42, 292, 146, 10, 0x19E7);
    g.setTextDatum(middle_center); g.setFont(&fonts::FreeSansBold9pt7b); g.setTextColor(0x07FF, 0x0D16);
    g.drawString(APP_NAME[app], 160, 96);
    g.setFont(&fonts::Font2); g.setTextColor(0xC618, 0x0D16);
    g.drawString(app == APP_SPORTIFY ? ("TRACK #" + String(track) + (muted ? " MUTE" : "")) : ("P" + String(preset + 1) + (bypass ? " BYPASS" : " ACTIVE")), 160, 138);
  }

  if (millis() < toastUntil) {
    g.fillRoundRect(46, 206, 228, 26, 8, 0x10A3); g.drawRoundRect(46, 206, 228, 26, 8, enc1Atur ? 0xFD20 : 0x07FF);
    g.setTextDatum(middle_center); g.setFont(&fonts::Font2); g.setTextColor(TFT_WHITE, 0x10A3);
    g.drawString(fitText(g, toast, 212), 160, 219);
  }
  if (spriteReady) frame.pushSprite(0, 0);
}

void sendCors() {
  server.sendHeader("Access-Control-Allow-Origin", "*");
  server.sendHeader("Access-Control-Allow-Methods", "GET, OPTIONS");
  server.sendHeader("Access-Control-Allow-Private-Network", "true");
}

void sendState() {
  String j = "{\"app\":" + String(app) + ",\"appName\":\"" + String(APP_NAME[app]) +
             "\",\"homeSel\":" + String(homeSel) + ",\"listSel\":" + String(listSel) +
             ",\"preset\":" + String(preset) + ",\"bypass\":" + String(bypass ? "true" : "false") +
             ",\"muted\":" + String(muted ? "true" : "false") + ",\"track\":" + String(track) +
             ",\"enc1Mode\":\"" + String(enc1Atur ? "ATUR" : "PILIH") + "\",\"paramSel\":" + String(paramSel) +
             ",\"enc2Active\":" + String(app == APP_DRUM ? "true" : "false") +
             ",\"enc2Mode\":\"" + String(enc2Sens ? "SENS" : "PAD") + "\",\"padSel\":" + String(padSel) +
             ",\"kbOpen\":" + String(kbOpen ? "true" : "false") +
             ",\"query\":\"" + jsonEscape(query) + "\",\"toast\":\"" + jsonEscape(toast) + "\",";
  j += "\"potVal\":["; for (int i = 0; i < 6; i++) { j += String(paramVal[i]); if (i < 5) j += ","; } j += "],";
  j += "\"padVol\":["; for (int i = 0; i < 8; i++) { j += String(padVol[i]); if (i < 7) j += ","; } j += "],";
  j += "\"padSens\":["; for (int i = 0; i < 8; i++) { j += String(padSens[i]); if (i < 7) j += ","; } j += "]}";
  sendCors(); server.send(200, "application/json", j);
}

void setup() {
  Serial.begin(115200);
  loadPrefs();

  pinMode(PIN_ENC1_A, INPUT_PULLUP); pinMode(PIN_ENC1_B, INPUT_PULLUP); pinMode(PIN_ENC1_SW, INPUT_PULLUP);
  pinMode(PIN_ENC2_A, INPUT_PULLUP); pinMode(PIN_ENC2_B, INPUT_PULLUP); pinMode(PIN_ENC2_SW, INPUT_PULLUP);
  pinMode(PIN_BTN_PREV, INPUT_PULLUP); pinMode(PIN_BTN_BYPASS, INPUT_PULLUP);
  pinMode(PIN_BTN_NEXT, INPUT_PULLUP); pinMode(PIN_BTN_MODE, INPUT_PULLUP);
  pinMode(PIN_MUX_S0, OUTPUT); pinMode(PIN_MUX_S1, OUTPUT); pinMode(PIN_MUX_S2, OUTPUT);

  last1 = (digitalRead(PIN_ENC1_A) << 1) | digitalRead(PIN_ENC1_B);
  last2 = (digitalRead(PIN_ENC2_A) << 1) | digitalRead(PIN_ENC2_B);
  attachInterrupt(digitalPinToInterrupt(PIN_ENC1_A), isrEnc1, CHANGE);
  attachInterrupt(digitalPinToInterrupt(PIN_ENC1_B), isrEnc1, CHANGE);
  attachInterrupt(digitalPinToInterrupt(PIN_ENC2_A), isrEnc2, CHANGE);
  attachInterrupt(digitalPinToInterrupt(PIN_ENC2_B), isrEnc2, CHANGE);

  tft.init();
  frame.setColorDepth(16);
  spriteReady = frame.createSprite(320, 240);
  drawBoot();
  initI2S();

  WiFi.softAP("SKY-DSP-S3-ULTRA", "12345678");
  server.on("/", HTTP_GET, []() { sendCors(); server.send_P(200, "text/html", MONITOR_HTML); });
  server.on("/api/state", HTTP_OPTIONS, []() { sendCors(); server.send(204); });
  server.on("/api/action", HTTP_OPTIONS, []() { sendCors(); server.send(204); });
  server.on("/api/state", sendState);
  server.on("/api/action", []() {
    String cmd = server.arg("cmd"); int val = server.arg("val").toInt();
    if (cmd == "prev") onPrev();
    else if (cmd == "next") onNext();
    else if (cmd == "bypass") onBypass();
    else if (cmd == "mode") { app = (app + 1) % 13; listSel = 0; kbOpen = false; lastKey = 0; setToast(APP_NAME[app]); }
    else if (cmd == "home") { app = APP_HOME; kbOpen = false; lastKey = 0; setToast("HOME"); }
    else if (cmd == "open_app") { app = constrain(val, 0, 12); listSel = 0; kbOpen = false; lastKey = 0; setToast(APP_NAME[app]); }
    else if (cmd == "enc1_click") onEnc1Click();
    else if (cmd == "enc1_turn") onEnc1Turn(val == 0 ? 1 : val);
    else if (cmd == "enc2_click") onEnc2Click();
    else if (cmd == "enc2_turn") onEnc2Turn(val == 0 ? 1 : val);
    else if (cmd == "toggle_kb") { kbOpen = !kbOpen; dirty = true; }
    else if (cmd == "search_char") {
      String ch = server.arg("ch");
      if (ch == "CLR") { query = ""; lastKey = 0; }
      else if (ch == "BKSP" && query.length()) { query.remove(query.length() - 1); lastKey = 0; }
      else if (ch == "TUTUP") { kbOpen = false; }
      else if (query.length() < 16 && ch.length() > 0) { query += ch; lastKey = ch[0]; }
      dirty = true;
    }
    sendState();
  });
  server.begin();
  drawLCD();
}

void loop() {
  unsigned long now = millis();
  server.handleClient();
  scanDrumPads();
  flushPrefsIfDue(now);

  noInterrupts(); int c1 = d1; d1 = 0; int c2 = d2; d2 = 0; interrupts();
  if (abs(c1) >= 2) onEnc1Turn(c1 > 0 ? 1 : -1);
  if (abs(c2) >= 2) onEnc2Turn(c2 > 0 ? 1 : -1);

  static unsigned long lastPot = 0;
  if (now - lastPot > 35) {
    lastPot = now;
    static int ch = 0;
    int prevV = paramVal[ch];
    int curV = readMuxPotFiltered(ch);
    if (abs(curV - prevV) >= 2) dirty = true;
    ch++;
    if (ch >= 6) { ch = 0; potHistIdx = (potHistIdx + 1) % 4; }
  }

  if (btnPressedEdge(btnPrev, now))   onPrev();
  if (btnPressedEdge(btnBypass, now)) onBypass();
  if (btnPressedEdge(btnNext, now))   onNext();
  if (btnPressedEdge(btnMode, now))   { app = (app + 1) % 13; listSel = 0; kbOpen = false; lastKey = 0; setToast(APP_NAME[app]); }
  if (btnPressedEdge(btnEnc1Sw, now)) onEnc1Click();
  if (btnPressedEdge(btnEnc2Sw, now)) onEnc2Click();

  static unsigned long lastUi = 0;
  if (now - lastUi >= 50) {
    lastUi = now;
    if (dirty || (toastUntil > 0 && now >= toastUntil)) {
      if (toastUntil > 0 && now >= toastUntil) toastUntil = 0;
      dirty = false;
      drawLCD();
    }
  }
}
