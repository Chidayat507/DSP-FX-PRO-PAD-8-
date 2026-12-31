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
    int prevV = paramVal[ch], curV = readMuxPotFiltered(ch);
    if (abs(curV - prevV) >= 2) dirty = true;
    if (++ch >= 6) { ch = 0; potHistIdx = (potHistIdx + 1) % 4; }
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
