// ================== LIBRARIES ==================
#include <WiFi.h>
#include <PubSubClient.h>
#include <ArduinoJson.h>
#include <Wire.h>
#include <LiquidCrystal_I2C.h>
#include <MPU6050_tockn.h>
#include <Adafruit_BMP280.h>
#include <PCF8574.h>
#include <math.h>

// ===== WIFI CONFIG =====
const char* WIFI_SSID = "Hoan";
const char* WIFI_PASS = "qwertyuiop";

// ===== THINGSBOARD CLOUD =====
const char* TB_SERVER = "us.thingsboard.cloud";
const char* ACCESS_TOKEN = "AjShjLLWr2gHMOxx7Ozt";

WiFiClient espClient;
PubSubClient client(espClient);

// ===== PCF8574 BUTTON MODULE =====
PCF8574 pcf(0x20);

#define BTN_NEXT 0
#define BTN_UP   1
#define BTN_DOWN 2
#define BTN_SET  3
#define BTN_BACK 4

// ===== IO PINS =====
#define SDA_PIN 32
#define SCL_PIN 33
#define BUZZER_PIN 14
#define ALERT_LED 13
#define WIFI_LED 16   // ACTIVE-LOW LED

LiquidCrystal_I2C lcd(0x27, 20, 4);
MPU6050 mpu(Wire);
Adafruit_BMP280 bmp;

unsigned long lastSend = 0;
unsigned long lastLCD  = 0;
bool wasDanger = false;

// ===== CONFIG LIMIT =====
float rollLimit  = 35;
float pitchLimit = 35;
float tempLimit  = 40;
float pressLimit = 995;     // ngưỡng áp suất báo bão (hPa)

const float NORMAL_PRESS = 1013.25; // baseline để tính % bão

int menuPage  = 0;   // 0: main, 1: menu page 1, 3: menu page 2 (press), 2: edit
int menuIndex = 0;   // 0..2 (Roll/Pitch/Temp) hoặc 3 (Press)

// ===== MENU RENDER STATE (anti-flicker) =====
int lastMenuRenderPage  = -1;
int lastMenuRenderIndex = -1;
float lastEditValue     = NAN;

// ===== BUTTON DEBOUNCE =====
bool readButton(uint8_t pin) {
  static unsigned long lastPress = 0;
  if (millis() - lastPress < 180) return false;

  if (pcf.digitalRead(pin) == LOW) {
    lastPress = millis();
    return true;
  }
  return false;
}

// ===== CLEAR LCD CORRECTLY =====
void clearLCDLines() {
  for (int i = 0; i < 4; i++) {
    lcd.setCursor(0, i);
    lcd.print("                    "); // 20 spaces
  }
}

// ===== PRINT EXACT 20 CHARS PER LINE (no leftover chars) =====
void lcdPrintLine(uint8_t row, const String &text) {
  lcd.setCursor(0, row);
  for (int i = 0; i < 20; i++) {
    if (i < (int)text.length()) lcd.print(text[i]);
    else lcd.print(' ');
  }
}

// ===== ANGLE NORMALIZE =====
float normalizeAngle(float angle) {
  if (angle > 180) angle -= 360;
  if (angle < -180) angle += 360;
  return angle;
}

void connectWiFi() {
  WiFi.begin(WIFI_SSID, WIFI_PASS);
  while (WiFi.status() != WL_CONNECTED) delay(200);
}

void connectThingsBoard() {
  while (!client.connected()) {
    client.connect("ESP32_Device", ACCESS_TOKEN, NULL);
    delay(300);
  }
}

void forceMenuRedraw() {
  lastMenuRenderPage = -1;
  lastMenuRenderIndex = -1;
  lastEditValue = NAN;
}

void setup() {
  Serial.begin(115200);
  Wire.begin(SDA_PIN, SCL_PIN);

  pinMode(BUZZER_PIN, OUTPUT);
  pinMode(ALERT_LED, OUTPUT);
  pinMode(WIFI_LED, OUTPUT);

  // ===== LCD Boot =====
  lcd.init();
  lcd.backlight();

  clearLCDLines();
  lcd.setCursor(0,1); lcd.print("   DANG KHOI DONG...");
  lcd.setCursor(3,2); lcd.print("VUI LONG CHO!      ");
  delay(2500);

  clearLCDLines();
  lcd.setCursor(7,1); lcd.print("READY!");
  delay(1500);

  clearLCDLines();
  lcd.setCursor(2,1); lcd.print(" THIET BI GIAM SAT");
  lcd.setCursor(1,2); lcd.print("AN TOAN TAU THUY   ");
  delay(1500);

  clearLCDLines();

  // ===== SENSOR INIT =====
  mpu.begin();
  mpu.calcGyroOffsets(true);

  if (!bmp.begin(0x76)) {
    clearLCDLines();
    lcd.setCursor(0,1); lcd.print("BMP ERROR!");
    while(1);
  }

  // ===== BUTTON INIT =====
  pcf.begin(); // nên begin trước rồi mới pinMode
  pcf.pinMode(BTN_NEXT, INPUT_PULLUP);
  pcf.pinMode(BTN_UP, INPUT_PULLUP);
  pcf.pinMode(BTN_DOWN, INPUT_PULLUP);
  pcf.pinMode(BTN_SET, INPUT_PULLUP);
  pcf.pinMode(BTN_BACK, INPUT_PULLUP);

  connectWiFi();
  client.setServer(TB_SERVER, 1883);
  connectThingsBoard();
}

void loop() {
  // LED WiFi active-low
  digitalWrite(WIFI_LED, WiFi.status() == WL_CONNECTED ? LOW : HIGH);

  if (!client.connected()) connectThingsBoard();
  client.loop();

  // ===== READ SENSOR =====
  mpu.update();
  float roll     = normalizeAngle(mpu.getAngleX());
  float pitch    = normalizeAngle(mpu.getAngleY());
  float temp     = bmp.readTemperature();
  float pressure = bmp.readPressure() / 100.0;   // hPa

  // ===== % RỦI RO NGHIÊNG =====
  float maxTilt = max(abs(roll), abs(pitch));
  float tiltRiskPercent = (maxTilt / rollLimit) * 100.0;
  if (tiltRiskPercent > 100) tiltRiskPercent = 100;

  // ===== % RỦI RO NHIỆT =====
  float tempRiskPercent = (temp / tempLimit) * 100.0;
  if (tempRiskPercent > 100) tempRiskPercent = 100;

  // ===== % BÁO HIỆU BÃO THEO ÁP SUẤT =====
  float stormRiskPercent = 0;
  float denom = (NORMAL_PRESS - pressLimit);
  if (denom > 1) {
    stormRiskPercent = ((NORMAL_PRESS - pressure) / denom) * 100.0;
  }
  if (stormRiskPercent < 0) stormRiskPercent = 0;
  if (stormRiskPercent > 100) stormRiskPercent = 100;

  bool dangerTilt  = (tiltRiskPercent  >= 100);
  bool dangerTemp  = (tempRiskPercent  >= 100);
  bool dangerStorm = (stormRiskPercent >= 100);
  bool danger      = dangerTilt || dangerTemp || dangerStorm;

  // ===== ALARM =====
  static unsigned long lastBlink = 0;
  static bool blink = false;

  if (danger) {
    if (!wasDanger) { clearLCDLines(); }
    if (millis() - lastBlink > 50) {
      lastBlink = millis();
      blink = !blink;
      digitalWrite(ALERT_LED, blink);
      digitalWrite(BUZZER_PIN, blink);
    }
  } else {
    if (wasDanger) { clearLCDLines(); }
    digitalWrite(ALERT_LED, HIGH);
    digitalWrite(BUZZER_PIN, LOW);
  }
  wasDanger = danger;

  // ============================
  //      LCD MAIN SCREEN
  // ============================
  if (millis() - lastLCD > 250) {
    lastLCD = millis();

    if (menuPage == 0) {
      if (danger) {
        lcd.setCursor(0,0); lcd.print("!!! NGUY HIEM !!!   ");

        // Ưu tiên: Nghiêng -> Nhiệt -> Bão
        if (dangerTilt) {
          lcd.setCursor(0,1); lcd.print("NGUY CO LAT TAU:");
          lcd.print((int)tiltRiskPercent); lcd.print("%   ");
        } else if (dangerTemp) {
          lcd.setCursor(0,1); lcd.print("NHIET DO VUOT NG:");
          lcd.print((int)tempRiskPercent); lcd.print("% ");
        } else if (dangerStorm) {
          lcd.setCursor(0,1); lcd.print("BAO - AP SUAT THAP:");
          lcd.print((int)stormRiskPercent); lcd.print("%");
        }

        lcd.setCursor(0,2); lcd.print("Roll : "); lcd.print(roll,1); lcd.print(" deg   ");
        lcd.setCursor(0,3); lcd.print("Press: "); lcd.print(pressure,1); lcd.print(" hPa  ");

      } else {
        lcd.setCursor(0,0); lcd.print("Roll : "); lcd.print(roll,1); lcd.print(" deg    ");
        lcd.setCursor(0,1); lcd.print("Pitch: "); lcd.print(pitch,1); lcd.print(" deg   ");
        lcd.setCursor(0,2); lcd.print("Temp : "); lcd.print(temp,1); lcd.print(" C     ");
        lcd.setCursor(0,3); lcd.print("Press: "); lcd.print(pressure,1); lcd.print(" hPa  ");
      }
    }
  }

  // ============================
  //            MENU
  // ============================

  // Vào menu
  if (menuPage == 0 && readButton(BTN_SET)) {
    menuPage = 1;      // MENU 1/2
    menuIndex = 0;     // Roll
    clearLCDLines();
    forceMenuRedraw();
  }

  // ------- MENU 1/2: Roll / Pitch / Temp -------
  else if (menuPage == 1) {
    if (menuPage != lastMenuRenderPage || menuIndex != lastMenuRenderIndex) {
      clearLCDLines();
      lastMenuRenderPage = menuPage;
      lastMenuRenderIndex = menuIndex;

      lcdPrintLine(0, "  MENU CAI DAT (1/2)");
      lcdPrintLine(1, (menuIndex==0) ? "> Roll Limit"  : "  Roll Limit");
      lcdPrintLine(2, (menuIndex==1) ? "> Pitch Limit" : "  Pitch Limit");
      lcdPrintLine(3, (menuIndex==2) ? "> Temp Limit  (NEXT)" : "  Temp Limit  (NEXT)");
    }

    // NEXT: cuộn trong trang 1; nếu đang Temp -> sang MENU 2/2
    if (readButton(BTN_NEXT)) {
      if (menuIndex < 2) {
        menuIndex++;
      } else {
        menuPage = 3;   // MENU 2/2
        menuIndex = 3;  // Press
        clearLCDLines();
        forceMenuRedraw();
      }
    }

    if (readButton(BTN_SET))  {
      menuPage = 2;        // edit
      clearLCDLines();
      forceMenuRedraw();
    }
    if (readButton(BTN_BACK)) {
      menuPage = 0;
      clearLCDLines();
      forceMenuRedraw();
    }
  }

  // ------- MENU 2/2: Press Limit (trang riêng) -------
  else if (menuPage == 3) {
    if (menuPage != lastMenuRenderPage || menuIndex != lastMenuRenderIndex) {
      clearLCDLines();
      lastMenuRenderPage = menuPage;
      lastMenuRenderIndex = menuIndex;

      lcdPrintLine(0, "  MENU CAI DAT (2/2)");
      lcdPrintLine(1, "> Press Limit");
      lcdPrintLine(2, "SET: Edit  BACK: <");
      lcdPrintLine(3, "NEXT: Ve trang 1");
    }

    if (readButton(BTN_NEXT)) {
      menuPage = 1;
      menuIndex = 0;
      clearLCDLines();
      forceMenuRedraw();
    }

    if (readButton(BTN_SET))  {
      menuPage = 2;        // edit press
      clearLCDLines();
      forceMenuRedraw();
    }
    if (readButton(BTN_BACK)) {
      menuPage = 1;        // quay về trang 1, trỏ ở Temp cho tiện
      menuIndex = 2;
      clearLCDLines();
      forceMenuRedraw();
    }
  }

  // ------- EDIT VALUE (page 2) -------
  else if (menuPage == 2) {
    float *pv = nullptr;
    float step = 1;

    if (menuIndex == 0) { pv = &rollLimit;  step = 5; }
    if (menuIndex == 1) { pv = &pitchLimit; step = 5; }
    if (menuIndex == 2) { pv = &tempLimit;  step = 1; }
    if (menuIndex == 3) { pv = &pressLimit; step = 5; }

    // Update value by buttons
    if (readButton(BTN_UP))   *pv += step;
    if (readButton(BTN_DOWN)) *pv -= step;

    // clamp Press Limit
    if (menuIndex == 3) {
      if (*pv < 850)  *pv = 850;
      if (*pv > 1020) *pv = 1020;
    }

    // redraw ONLY when value changes (anti-flicker)
    if (isnan(lastEditValue) || fabs(*pv - lastEditValue) >= 0.1f) {
      lastEditValue = *pv;

      lcdPrintLine(0, "Cai dat gia tri:");

      if (menuIndex == 0) {
        lcdPrintLine(1, "Roll Limit:");
        lcdPrintLine(2, String((int)*pv) + " deg");
      } else if (menuIndex == 1) {
        lcdPrintLine(1, "Pitch Limit:");
        lcdPrintLine(2, String((int)*pv) + " deg");
      } else if (menuIndex == 2) {
        lcdPrintLine(1, "Temp Limit:");
        lcdPrintLine(2, String(*pv, 1) + " C");
      } else { // 3
        lcdPrintLine(1, "Press Limit:");
        lcdPrintLine(2, String((int)*pv) + " hPa");
      }

      lcdPrintLine(3, "UP/DOWN  SET OK");
    }

    // Exit edit -> về đúng trang menu
    if (readButton(BTN_SET) || readButton(BTN_BACK)) {
      if (menuIndex == 3) menuPage = 3;  // Press -> MENU 2/2
      else menuPage = 1;                 // Roll/Pitch/Temp -> MENU 1/2
      clearLCDLines();
      forceMenuRedraw();
    }
  }

  // ============================
  //    SEND TO THINGSBOARD
  // ============================
  if (millis() - lastSend > 1000) {
    lastSend = millis();

    StaticJsonDocument<320> doc;
    doc["roll"] = roll;
    doc["pitch"] = pitch;
    doc["temperature"] = temp;
    doc["pressure"] = pressure;

    doc["tilt_risk_percent"]  = tiltRiskPercent;
    doc["temp_risk_percent"]  = tempRiskPercent;
    doc["storm_risk_percent"] = stormRiskPercent;

    doc["alert"] = danger;

    char buffer[320];
    serializeJson(doc, buffer);
    client.publish("v1/devices/me/telemetry", buffer);
}
}