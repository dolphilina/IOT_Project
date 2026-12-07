#include <Arduino.h>
#include <WiFi.h>
#include <PubSubClient.h>
#include <ArduinoJson.h>
#include <Wire.h>
#include <Adafruit_GFX.h>
#include <Adafruit_SSD1306.h>
#include <DHT.h>
#include <time.h>

// ================== 1. WI-FI (только 2.4 ГГц!) ==================
#include "secrets.h"
const char* WIFI_SSID = SECRET_SSID;
const char* WIFI_PASS = SECRET_PASS;
// ================== 2. MQTT (как в настройках сайта) ==================
const char* MQTT_HOST    = "broker.emqx.io";
const int   MQTT_PORT    = 1883;                         // ESP - обычный MQTT, сайт - WSS 8084
const char* TOPIC_PREFIX = "dolphilina/iot_greenhouse";

// ================== 3. ПИНЫ ==================
const int PIN_SOIL      = 34;  // почва AOUT
const int PIN_WATER     = 35;  // HW-038 S
const int PIN_WATER_PWR = 27;  // HW-038 +
const int PIN_LDR       = 32;  // фоторезистор
const int PIN_DHT       = 4;   // DHT11 DATA
const int PIN_SDA       = 21;  // OLED SDA
const int PIN_SCL       = 22;  // OLED SCL
const int PIN_PUMP      = 18;  // MOSFET насос
const int PIN_HEATER    = 19;  // MOSFET нагреватель (если не подключён - не страшно)
const int PIN_MIST      = 23;  // MOSFET увлажнитель (в README сайта указан 33)
const int PIN_LED       = 25;  // MOSFET LED-лента
const int PIN_FAN       = 26;  // MOSFET кулер

// ================== 4. КАЛИБРОВКА (сырые значения из монитора) ==================
const int SOIL_DRY_RAW    = 3200;  // датчик почвы в воздухе
const int SOIL_WET_RAW    = 1300;  // датчик почвы в стакане воды
const int WATER_EMPTY_RAW = 400;   // HW-038 сухой
const int WATER_FULL_RAW  = 2000;  // HW-038 опущен в воду до верха дорожек
const int LIGHT_DARK_RAW  = 100;   // фоторезистор закрыт рукой
const int LIGHT_BRIGHT_RAW = 3500; // фоторезистор под ярким светом

// ================== 5. БЕЗОПАСНОСТЬ И ВРЕМЯ ==================
const unsigned long PUMP_PULSE_MS      = 2000;              // один импульс полива
const unsigned long PUMP_SOAK_MS       = 60000;             // пауза между импульсами (впитывание)
const int           PUMP_MAX_PULSES    = 5;                 // макс. импульсов за один цикл
const unsigned long PUMP_CYCLE_PAUSE_MS = 30UL * 60 * 1000; // между циклами полива
const unsigned long PUMP_MANUAL_MAX_MS = 10000;             // ручной полив не дольше 10 с
const int LAMP_BRIGHTNESS  = 200;   // 0..255
const int LAMP_START_HOUR  = 8;     // лампа работает только с 8:00
const int LAMP_END_HOUR    = 22;    // до 22:00
const unsigned long SENSOR_PERIOD_MS    = 2500;
const unsigned long TELEMETRY_PERIOD_MS = 5000;

// ================== УСТАВКИ (приходят с сайта, это значения по умолчанию) ==================
struct Thresholds {
  float tempMin = 20, tempMax = 27;
  float humMin = 50, humMax = 78;
  float soilMin = 35, soilMax = 55;
  float lightMin = 40, waterMinSafe = 15;
} th;

struct Actuators { bool pump = false, heater = false, humidifier = false, light = false, fan = false; };
Actuators manualCmd;   // команды с сайта (ручной режим)
Actuators out;         // что реально включено

// ================== ОБЪЕКТЫ ==================
DHT dht(PIN_DHT, DHT11);
Adafruit_SSD1306 display(128, 64, &Wire, -1);
WiFiClient wifiClient;
PubSubClient mqtt(wifiClient);
String topicTelemetry, topicControl, topicStatus;

// ================== СОСТОЯНИЕ ==================
float airTemp = NAN, airHum = NAN;
bool dhtOk = false, oledOk = false;
int soilRaw = 0, waterRaw = 0, ldrRaw = 0;
int soilPct = 0, waterPct = 0, lightPct = 0;
bool autoMode = true;

bool pumpOn = false;
unsigned long pumpOffAt = 0, lastPulseEnd = 0, lastCycleEnd = 0;
bool wateringCycle = false, everCycled = false;
int pulses = 0;
bool prevManualPump = false;

bool heaterWanted = false, fanWanted = false, mistWanted = false, lightWanted = false;

unsigned long lastSensors = 0, lastTelemetry = 0, lastMqttTry = 0, lastWifiTry = 0;

// ================== ДАТЧИКИ ==================
int readAvg(int pin) {
  long sum = 0;
  for (int i = 0; i < 10; i++) { sum += analogRead(pin); delay(2); }
  return sum / 10;
}

int toPct(int raw, int raw0, int raw100) {
  return constrain(map(raw, raw0, raw100, 0, 100), 0, 100);
}

void readSensors() {
  float t = dht.readTemperature();
  float h = dht.readHumidity();
  if (isnan(t) || isnan(h)) dhtOk = false;
  else { airTemp = t; airHum = h; dhtOk = true; }

  soilRaw = readAvg(PIN_SOIL);
  soilPct = toPct(soilRaw, SOIL_DRY_RAW, SOIL_WET_RAW);

  digitalWrite(PIN_WATER_PWR, HIGH);   // питание HW-038 только на время замера
  delay(20);
  waterRaw = readAvg(PIN_WATER);
  digitalWrite(PIN_WATER_PWR, LOW);
  waterPct = toPct(waterRaw, WATER_EMPTY_RAW, WATER_FULL_RAW);

  ldrRaw = readAvg(PIN_LDR);
  lightPct = toPct(ldrRaw, LIGHT_DARK_RAW, LIGHT_BRIGHT_RAW);

  Serial.printf("T=%.1f H=%.0f | soil raw=%d %d%% | water raw=%d %d%% | light raw=%d %d%% | %s | P=%d H=%d M=%d L=%d F=%d\n",
                airTemp, airHum, soilRaw, soilPct, waterRaw, waterPct, ldrRaw, lightPct,
                autoMode ? "AUTO" : "MANUAL", out.pump, out.heater, out.humidifier, out.light, out.fan);
}

bool lowWater() { return waterPct <= th.waterMinSafe; }

bool lampHoursNow() {
  struct tm ti;
  if (!getLocalTime(&ti, 10)) return true;
  return ti.tm_hour >= LAMP_START_HOUR && ti.tm_hour < LAMP_END_HOUR;
}

// ================== НАСОС ==================
void startPump(unsigned long durationMs) {
  if (lowWater()) return;
  pumpOn = true;
  pumpOffAt = millis() + durationMs;
}

void stopPump() {
  if (pumpOn) lastPulseEnd = millis();
  pumpOn = false;
}

void updatePump() {
  if (pumpOn && ((long)(millis() - pumpOffAt) >= 0 || lowWater())) stopPump();
}

void autoPump() {
  unsigned long now = millis();
  if (lowWater()) { wateringCycle = false; return; }

  bool pauseOver = !everCycled || now - lastCycleEnd > PUMP_CYCLE_PAUSE_MS;
  if (!wateringCycle && soilPct < th.soilMin && pauseOver) {
    wateringCycle = true;
    pulses = 0;
  }
  if (wateringCycle && (soilPct >= th.soilMax || pulses >= PUMP_MAX_PULSES)) {
    wateringCycle = false;
    everCycled = true;
    lastCycleEnd = now;
  }
  if (wateringCycle && !pumpOn && (pulses == 0 || now - lastPulseEnd >= PUMP_SOAK_MS)) {
    startPump(PUMP_PULSE_MS);
    pulses++;
  }
}

void manualPump() {
  if (manualCmd.pump && !prevManualPump) startPump(PUMP_MANUAL_MAX_MS);  // нажали "вкл"
  if (!manualCmd.pump && pumpOn) stopPump();                             // нажали "выкл"
  prevManualPump = manualCmd.pump;
}

// ================== АВТОМАТИКА (как на сайте) ==================
void autoClimate() {
  if (!dhtOk) {
    heaterWanted = false; mistWanted = false;
  } else {
    if (airTemp < th.tempMin) heaterWanted = true;
    else if (airTemp >= th.tempMin + 2) heaterWanted = false;

    if (airTemp > th.tempMax || airHum > th.humMax) fanWanted = true;
    else if (airTemp <= th.tempMax - 2 && airHum <= th.humMax - 5) fanWanted = false;
    if (heaterWanted && airTemp < th.tempMin + 1) fanWanted = false;

    if (airHum < th.humMin) mistWanted = true;
    else if (airHum >= th.humMin + 8) mistWanted = false;
  }

  if (!lampHoursNow()) lightWanted = false;
  else if (lightPct < th.lightMin) lightWanted = true;
  else if (lightPct >= th.lightMin + 15) lightWanted = false;
}

void manualClimate() {
  heaterWanted = manualCmd.heater;
  fanWanted    = manualCmd.fan;
  mistWanted   = manualCmd.humidifier;
  lightWanted  = manualCmd.light;
}

// ================== ВЫХОДЫ + БЛОКИРОВКИ ==================
void applyOutputs() {
  bool mistPulse = (millis() % 40000UL) < 10000UL;   // туман: 10 с работа / 30 с пауза

  out.pump       = pumpOn;
  out.humidifier = mistWanted && mistPulse && !pumpOn && !lowWater();
  out.light      = lightWanted && !pumpOn;          // ток powerbank: лента гаснет на время полива
  out.heater     = heaterWanted;
  out.fan        = fanWanted && !out.humidifier;

  digitalWrite(PIN_PUMP,   out.pump ? HIGH : LOW);
  digitalWrite(PIN_MIST,   out.humidifier ? HIGH : LOW);
  digitalWrite(PIN_HEATER, out.heater ? HIGH : LOW);
  ledcWrite(PIN_LED, out.light ? LAMP_BRIGHTNESS : 0);
  ledcWrite(PIN_FAN, out.fan ? 255 : 0);
}

// ================== MQTT ==================
void onMqttMessage(char* topic, byte* payload, unsigned int length) {
  StaticJsonDocument<1024> doc;
  if (deserializeJson(doc, payload, length)) return;

  const char* mode = doc["mode"] | "auto";
  bool newAuto = strcmp(mode, "auto") == 0;
  if (newAuto != autoMode) {
    autoMode = newAuto;
    stopPump();
    wateringCycle = false;
    Serial.println(autoMode ? "Режим: АВТО" : "Режим: РУЧНОЙ");
  }

  JsonObject a = doc["actuators"];
  if (!a.isNull()) {
    manualCmd.pump       = a["pump"] | false;
    manualCmd.heater     = a["heater"] | false;
    manualCmd.humidifier = a["humidifier"] | false;
    manualCmd.light      = a["light"] | false;
    manualCmd.fan        = a["fan"] | false;
  }

  JsonObject t = doc["thresholds"];
  if (!t.isNull()) {
    th.tempMin      = t["tempMin"] | th.tempMin;
    th.tempMax      = t["tempMax"] | th.tempMax;
    th.humMin       = t["humMin"] | th.humMin;
    th.humMax       = t["humMax"] | th.humMax;
    th.soilMin      = t["soilMin"] | th.soilMin;
    th.soilMax      = t["soilMax"] | th.soilMax;
    th.lightMin     = t["lightMin"] | th.lightMin;
    th.waterMinSafe = t["waterMinSafe"] | th.waterMinSafe;
  }
}

void mqttReconnect() {
  if (WiFi.status() != WL_CONNECTED || mqtt.connected() || pumpOn) return;
  if (millis() - lastMqttTry < 5000) return;
  lastMqttTry = millis();

  String clientId = "esp32-gh-" + String((uint32_t)ESP.getEfuseMac(), HEX);
  Serial.print("MQTT подключение... ");
  if (mqtt.connect(clientId.c_str(), topicStatus.c_str(), 0, true, "offline")) {
    Serial.println("OK");
    mqtt.publish(topicStatus.c_str(), "online", true);
    mqtt.subscribe(topicControl.c_str());
  } else {
    Serial.printf("ошибка %d\n", mqtt.state());
  }
}

void publishTelemetry() {
  if (!mqtt.connected()) return;
  StaticJsonDocument<512> doc;
  if (dhtOk) {
    doc["airTemp"] = round(airTemp * 10) / 10.0;
    doc["airHumidity"] = (int)round(airHum);
  }
  doc["soilMoisture"] = soilPct;
  doc["waterLevel"]   = waterPct;
  doc["lightLevel"]   = lightPct;
  doc["mode"]         = autoMode ? "auto" : "manual";
  JsonObject a = doc.createNestedObject("actuators");
  a["pump"] = out.pump;
  a["heater"] = out.heater;
  a["humidifier"] = out.humidifier;
  a["light"] = out.light;
  a["fan"] = out.fan;

  char buf[512];
  size_t n = serializeJson(doc, buf);
  mqtt.publish(topicTelemetry.c_str(), (const uint8_t*)buf, n, false);
}

// ================== ДИСПЛЕЙ ==================
void updateDisplay() {
  if (!oledOk) return;
  display.clearDisplay();
  display.setTextSize(1);
  display.setTextColor(SSD1306_WHITE);
  display.setCursor(0, 0);
  if (dhtOk) display.printf("T:%.1fC  H:%.0f%%\n", airTemp, airHum);
  else       display.println("T: --   H: --");
  display.printf("Soil:  %d%%\n", soilPct);
  display.printf("Water: %d%%%s\n", waterPct, lowWater() ? " LOW!" : "");
  display.printf("Light: %d%%\n", lightPct);
  display.printf("Mode: %s\n", autoMode ? "AUTO" : "MANUAL");
  display.printf("P%d H%d M%d L%d F%d\n", out.pump, out.heater, out.humidifier, out.light, out.fan);
  display.printf("WiFi:%s MQTT:%s",
                 WiFi.status() == WL_CONNECTED ? "OK" : "--",
                 mqtt.connected() ? "OK" : "--");
  display.display();
}

// ================== SETUP / LOOP ==================
void setup() {
  // всё выключено с первой секунды
  pinMode(PIN_PUMP, OUTPUT);      digitalWrite(PIN_PUMP, LOW);
  pinMode(PIN_MIST, OUTPUT);      digitalWrite(PIN_MIST, LOW);
  pinMode(PIN_HEATER, OUTPUT);    digitalWrite(PIN_HEATER, LOW);
  pinMode(PIN_WATER_PWR, OUTPUT); digitalWrite(PIN_WATER_PWR, LOW);
  ledcAttach(PIN_LED, 5000, 8);   ledcWrite(PIN_LED, 0);
  ledcAttach(PIN_FAN, 10000, 8);  ledcWrite(PIN_FAN, 0);

  Serial.begin(115200);
  delay(500);
  Serial.println("\n=== Greenhouse SCADA - ESP32 ===");

  dht.begin();
  Wire.begin(PIN_SDA, PIN_SCL);
  oledOk = display.begin(SSD1306_SWITCHCAPVCC, 0x3C);
  if (!oledOk) Serial.println("OLED не найден (SDA=21, SCL=22, адрес 0x3C)");

  topicTelemetry = String(TOPIC_PREFIX) + "/telemetry";
  topicControl   = String(TOPIC_PREFIX) + "/control";
  topicStatus    = String(TOPIC_PREFIX) + "/status";

  WiFi.mode(WIFI_STA);
  WiFi.begin(WIFI_SSID, WIFI_PASS);
  Serial.print("WiFi");
  unsigned long start = millis();
  while (WiFi.status() != WL_CONNECTED && millis() - start < 20000) { delay(500); Serial.print("."); }
  Serial.println(WiFi.status() == WL_CONNECTED ? " OK" : " нет (работаю автономно)");

  configTzTime("<+05>-5", "pool.ntp.org", "time.google.com");  // время Алматы

  mqtt.setServer(MQTT_HOST, MQTT_PORT);
  mqtt.setBufferSize(1024);           // команды сайта длиннее стандартных 256 байт
  mqtt.setCallback(onMqttMessage);

  readSensors();
}

void loop() {
  unsigned long now = millis();

  if (now - lastSensors >= SENSOR_PERIOD_MS) {
    lastSensors = now;
    readSensors();
    if (autoMode) autoClimate(); else manualClimate();
    updateDisplay();
  }

  updatePump();
  if (autoMode) autoPump(); else manualPump();
  applyOutputs();

  if (now - lastTelemetry >= TELEMETRY_PERIOD_MS) {
    lastTelemetry = now;
    publishTelemetry();
  }

  if (WiFi.status() != WL_CONNECTED && now - lastWifiTry > 30000) {
    lastWifiTry = now;
    WiFi.reconnect();
  }
  mqttReconnect();
  mqtt.loop();
}