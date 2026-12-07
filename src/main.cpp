// Smoke test for the Cardputer ADV: display, keyboard, speaker, WiFi scan, battery, serial.
//   letters/digits: show the key and play a tone pitched by it
//   Enter: WiFi scan (count + strongest RSSI)   BtnG0 (side button): beep
#include <M5Cardputer.h>
#include <WiFi.h>

static void status(const String& line) {
    auto& d = M5Cardputer.Display;
    d.fillRect(0, 100, d.width(), 35, TFT_BLACK);
    d.setCursor(4, 104);
    d.print(line);
    Serial.println(line);
}

void setup() {
    auto cfg = M5.config();
    M5Cardputer.begin(cfg, true);  // true = keyboard (TCA8418 on ADV)
    Serial.begin(115200);
    auto& d = M5Cardputer.Display;
    d.setRotation(1);
    d.setTextSize(1);
    d.fillScreen(TFT_BLACK);
    d.setTextColor(TFT_GREEN, TFT_BLACK);
    d.setCursor(4, 4);
    d.printf("board %d  %dx%d\n", (int)M5.getBoard(), d.width(), d.height());
    d.printf(" bat %d%% %dmV\n", M5.Power.getBatteryLevel(), M5.Power.getBatteryVoltage());
    d.println(" type: tone | Enter: wifi scan");
    M5Cardputer.Speaker.setVolume(96);
    WiFi.mode(WIFI_STA);
    WiFi.disconnect();
    Serial.printf("cardputer smoke test, board=%d\n", (int)M5.getBoard());
}

void loop() {
    M5Cardputer.update();
    static uint32_t beat = 0;
    if (millis() - beat >= 1000) {  // heartbeat: proves the app runs and serial works
        beat = millis();
        Serial.printf("[%lu s] heap %u bat %d%%\n", (unsigned long)(beat / 1000), (unsigned)ESP.getFreeHeap(), (int)M5.Power.getBatteryLevel());
    }
    if (M5Cardputer.BtnA.wasPressed()) M5Cardputer.Speaker.tone(2000, 80);
    if (!M5Cardputer.Keyboard.isChange() || !M5Cardputer.Keyboard.isPressed()) return;
    auto ks = M5Cardputer.Keyboard.keysState();
    if (ks.enter) {
        status("scanning...");
        int n = WiFi.scanNetworks();
        int best = -127;
        for (int i = 0; i < n; i++) best = max(best, (int)WiFi.RSSI(i));
        status(String(n) + " APs, best " + best + " dBm");
        WiFi.scanDelete();
        return;
    }
    for (char c : ks.word) {
        float f = 220.0f * powf(2.0f, (c % 36) / 12.0f);
        M5Cardputer.Speaker.tone(f, 120);
        status(String("key '") + c + "' -> " + (int)f + " Hz");
    }
}
