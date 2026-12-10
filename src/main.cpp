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
const int PIN_DHT       = 4;   // DHT11 DATA
const int PIN_SDA       = 21;  // OLED SDA
const int PIN_SCL       = 22;  // OLED SCK
const int PIN_PUMP      = 18;  // MOSFET насос
const int PIN_MIST      = 23;  // MOSFET увлажнитель
const int PIN_LED       = 25;  // MOSFET LED-лента
const int PIN_FAN       = 26;  // MOSFET кулер

// ================== 4. КАЛИБРОВКА (сырые значения из монитора) ==================
const int SOIL_DRY_RAW    = 3200;  // датчик почвы в воздухе
const int SOIL_WET_RAW    = 1300;  // датчик почвы в стакане воды
const int WATER_EMPTY_RAW = 150;   // HW-038 сухой (было 400 - датчик не замечал мелкую воду)
const int WATER_FULL_RAW  = 1000;  // HW-038: 100% достигается раньше (было 1600)

// ================== 5. БЕЗОПАСНОСТЬ И ВРЕМЯ ==================
// Насос мощный: в авто за один цикл полива - ОДИН короткий рывок, потом пауза PUMP_CYCLE_PAUSE_MS.
const unsigned long PUMP_PULSE_MS      = 700;               // длина рывка, мс (было 2000)
const unsigned long PUMP_SOAK_MS       = 60000;             // пауза между импульсами (впитывание)
const int           PUMP_MAX_PULSES    = 1;                 // импульсов за цикл (было 5)
const unsigned long PUMP_CYCLE_PAUSE_MS = 30UL * 60 * 1000; // между циклами полива
const unsigned long PUMP_MANUAL_MAX_MS = 10000;             // ручной полив не дольше 10 с
const int LAMP_BRIGHTNESS  = 255;   // 0..255 (255 = максимум, лента горит без ШИМ)
const int LAMP_START_HOUR  = 8;     // лампа работает только с 8:00
const int LAMP_END_HOUR    = 22;    // до 22:00
const unsigned long MIST_ON_MS  = 30000;  // увлажнитель в авто: работает 30 с (было 10 с)
const unsigned long MIST_OFF_MS = 10000;  // ...и отдыхает 10 с (было 30 с). 0 = работает без пауз
const int           MIST_BAND   = 10;     // увлажняет до humMin + 10% (было +8%)
const unsigned long SENSOR_PERIOD_MS    = 2500;
const unsigned long TELEMETRY_PERIOD_MS = 5000;

// ================== УСТАВКИ (приходят с сайта, это значения по умолчанию) ==================
struct Thresholds {
  float tempMin = 20, tempMax = 27;
  float humMin = 30, humMax = 50;
  float soilMin = 35, soilMax = 55;
  float lightMin = 40, waterMinSafe = 15;
} th;

struct Actuators { bool pump = false, humidifier = false, light = false, fan = false; };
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
int soilRaw = 0, waterRaw = 0;
int soilPct = 0, waterPct = 0, lightPct = 0;
bool autoMode = true;

bool pumpOn = false;
unsigned long pumpOffAt = 0, lastPulseEnd = 0, lastCycleEnd = 0;
bool wateringCycle = false, everCycled = false;
int pulses = 0;
bool prevManualPump = false;

bool fanWanted = false, mistWanted = false, lightWanted = false;

unsigned long lastSensors = 0, lastTelemetry = 0, lastMqttTry = 0, lastWifiTry = 0;

// ================== ДАТЧИКИ ==================
// 24 замера за ~40 мс (2 периода мерцания ламп 50 Гц), сортируем,
// отбрасываем по 6 самых больших и маленьких выбросов, усредняем середину.
int readAvg(int pin) {
  const int N = 24, CUT = 6;
  int v[N];
  for (int i = 0; i < N; i++) { v[i] = analogRead(pin); delayMicroseconds(1700); }
  for (int i = 1; i < N; i++) {              // сортировка вставками
    int x = v[i], j = i - 1;
    while (j >= 0 && v[j] > x) { v[j + 1] = v[j]; j--; }
    v[j + 1] = x;
  }
  long sum = 0;
  for (int i = CUT; i < N - CUT; i++) sum += v[i];
  return sum / (N - 2 * CUT);
}

int toPct(int raw, int raw0, int raw100) {
  return constrain(map(raw, raw0, raw100, 0, 100), 0, 100);
}

// DHT11 опрашивается отдельно, раз в секунду (быстрее он не умеет).
// Одиночный сбой не сбрасывает показания: датчик считается потерянным
// только после 5 неудач подряд, тогда его переинициализируем и ищем дальше.
const unsigned long DHT_PERIOD_MS = 1000;
unsigned long lastDht = 0;
int dhtFails = 0;

void readDht() {
  float t = dht.readTemperature(false, true);   // true = не брать кэш библиотеки
  float h = dht.readHumidity();                  // значение из того же чтения
  if (!isnan(t) && !isnan(h)) {
    if (!dhtOk) Serial.printf("DHT11 найден: T=%.1f H=%.0f\n", t, h);
    airTemp = t; airHum = h; dhtOk = true; dhtFails = 0;
    return;
  }
  dhtFails++;
  if (dhtFails == 5) {
    dhtOk = false;
    Serial.println("DHT11 не отвечает 5 с, переподключаю и ищу каждую секунду...");
  }
  if (dhtFails >= 5 && dhtFails % 10 == 5) dht.begin();   // переинициализация раз в 10 с
}

void readSensors() {

  soilRaw = readAvg(PIN_SOIL);
  soilPct = toPct(soilRaw, SOIL_DRY_RAW, SOIL_WET_RAW);

  digitalWrite(PIN_WATER_PWR, HIGH);   // питание HW-038 только на время замера
  delay(50);                           // даём датчику установиться
  int waterNow = readAvg(PIN_WATER);
  digitalWrite(PIN_WATER_PWR, LOW);
  // Сглаживание во времени: гасит рябь воды и шум АЦП.
  static float waterSmooth = -1;
  waterSmooth = (waterSmooth < 0) ? waterNow : waterSmooth * 0.7f + waterNow * 0.3f;
  waterRaw = (int)roundf(waterSmooth);
  // HW-038 нелинейный: первые миллиметры воды дают слабый сигнал.
  // Корень делает датчик чувствительнее у дна: 10% линейных -> 32%.
  int waterLin = toPct(waterRaw, WATER_EMPTY_RAW, WATER_FULL_RAW);
  waterPct = (int)roundf(sqrtf(waterLin / 100.0f) * 100.0f);

  Serial.printf("T=%.1f H=%.0f | soil raw=%d %d%% | water raw=%d %d%% | light=%d%% | %s | P=%d M=%d L=%d F=%d\n",
                airTemp, airHum, soilRaw, soilPct, waterRaw, waterPct, lightPct,
                autoMode ? "AUTO" : "MANUAL", out.pump, out.humidifier, out.light, out.fan);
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
    mistWanted = false;
  } else {
    if (airTemp > th.tempMax || airHum > th.humMax) fanWanted = true;
    else if (airTemp <= th.tempMax - 2 && airHum <= th.humMax - 5) fanWanted = false;

    if (airHum < th.humMin) mistWanted = true;
    else if (airHum >= th.humMin + MIST_BAND) mistWanted = false;
  }

  // В авто фитолампа горит по расписанию.
  lightWanted = lampHoursNow();
}

void manualClimate() {
  fanWanted    = manualCmd.fan;
  mistWanted   = manualCmd.humidifier;
  lightWanted  = manualCmd.light;
}

// ================== ОСВЕЩЁННОСТЬ (расчёт по фитолампе) ==================
// Плавная модель: лампа включилась -> уровень растёт к 100%,
// выключилась -> опускается к фоновым 20%. Звено первого порядка.
const float LIGHT_ON_PCT   = 100.0f;
const float LIGHT_BASE_PCT = 20.0f;   // фон, когда лампа выключена
const float LIGHT_RISE_S   = 4.0f;    // постоянная времени разгорания, с
const float LIGHT_FALL_S   = 6.0f;    // постоянная времени затухания, с

void updateLightModel() {
  static float level = LIGHT_BASE_PCT;
  static unsigned long last = millis();
  unsigned long now = millis();
  float dt = (now - last) / 1000.0f;
  last = now;
  float target = out.light ? LIGHT_ON_PCT : LIGHT_BASE_PCT;
  float tau = out.light ? LIGHT_RISE_S : LIGHT_FALL_S;
  level += (target - level) * (1.0f - expf(-dt / tau));
  lightPct = (int)roundf(level);
}

// ================== ВЫХОДЫ + БЛОКИРОВКИ ==================
void applyOutputs() {
  // В авто туман работает циклами MIST_ON_MS / MIST_OFF_MS, чтобы не залить теплицу.
  // В ручном режиме - непрерывно, пока включён тумблер на сайте.
  bool mistPulse = !autoMode || MIST_OFF_MS == 0 ||
                   (millis() % (MIST_ON_MS + MIST_OFF_MS)) < MIST_ON_MS;

  out.pump       = pumpOn;
  out.humidifier = mistWanted && mistPulse && !pumpOn;   // уровень воды не влияет
  out.light      = lightWanted && !pumpOn;          // ток powerbank: лента гаснет на время полива
  updateLightModel();                               // освещённость рассчитывается по состоянию фитолампы
  out.fan        = fanWanted && !out.humidifier;

  digitalWrite(PIN_PUMP,   out.pump ? HIGH : LOW);
  digitalWrite(PIN_MIST,   out.humidifier ? HIGH : LOW);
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
  display.printf("P%d M%d L%d F%d\n", out.pump, out.humidifier, out.light, out.fan);
  display.printf("WiFi:%s MQTT:%s",
                 WiFi.status() == WL_CONNECTED ? "OK" : "--",
                 mqtt.connected() ? "OK" : "--");
  display.display();
}

// ================== DHT11: проверка при запуске ==================
// У 3-ногого модуля DHT11 уже есть подтягивающий резистор, поэтому в покое линия DATA = HIGH.
// Включаем подтяжку к земле: если линия всё равно HIGH, значит модуль запитан и DATA подключён.
void checkDht() {
  pinMode(PIN_DHT, INPUT_PULLDOWN);
  delay(5);
  bool lineHigh = digitalRead(PIN_DHT);
  Serial.printf("DHT11 (GPIO %d): линия DATA в покое = %s\n", PIN_DHT, lineHigh ? "HIGH (ок)" : "LOW");
  if (!lineHigh) {
    Serial.println("  -> Модуль не запитан или DATA не на том пине. Проверьте подписи на модуле:");
    Serial.printf("     S/OUT/DATA -> GPIO %d, + / VCC -> 3V3 (или 5V), - / GND -> GND\n", PIN_DHT);
  }

  dht.begin();
  for (int i = 1; i <= 3; i++) {
    delay(2000);                                    // DHT11 нужно ~1-2 с после включения
    float t = dht.readTemperature(false, true);     // true = принудительное чтение
    float h = dht.readHumidity();
    if (!isnan(t) && !isnan(h)) {
      Serial.printf("DHT11 OK: T=%.1f C, H=%.0f %%\n", t, h);
      return;
    }
    Serial.printf("DHT11: попытка %d - нет ответа\n", i);
  }
  Serial.println("DHT11 не отвечает. Если линия HIGH, но ответа нет: попробуйте питание 5V вместо 3V3,");
  Serial.println("  проверьте, что это DHT11 (синий), а не DHT22 (белый), и что провод DATA не длиннее ~1 м.");
}

// ================== OLED: поиск дисплея на шине I2C ==================
// display.begin() возвращает true даже без дисплея, поэтому сначала проверяем,
// отвечает ли кто-то по адресу 0x3C / 0x3D.
uint8_t scanI2C(int sda, int scl) {
  Wire.end();
  Wire.begin(sda, scl);
  Wire.setClock(100000);
  uint8_t oledAddr = 0;
  int found = 0;
  Serial.printf("I2C скан (SDA=%d, SCL=%d):", sda, scl);
  for (uint8_t addr = 1; addr < 127; addr++) {
    Wire.beginTransmission(addr);
    if (Wire.endTransmission() == 0) {
      Serial.printf(" 0x%02X", addr);
      found++;
      if ((addr == 0x3C || addr == 0x3D) && !oledAddr) oledAddr = addr;
    }
  }
  Serial.println(found ? "" : " никого нет");
  return oledAddr;
}

bool setupOled() {
  uint8_t addr = scanI2C(PIN_SDA, PIN_SCL);
  if (!addr) {
    Serial.printf("OLED не найден на SDA=%d / SCL=%d. Проверьте: VCC->3V3, GND->GND, SDA->%d, SCL->%d\n",
                  PIN_SDA, PIN_SCL, PIN_SDA, PIN_SCL);
    return false;
  }
  if (!display.begin(SSD1306_SWITCHCAPVCC, addr)) {
    Serial.println("OLED: не хватило памяти под буфер экрана");
    return false;
  }
  display.clearDisplay();
  display.setTextSize(1);
  display.setTextColor(SSD1306_WHITE);
  display.setCursor(0, 0);
  display.println("Greenhouse");
  display.println("OLED OK");
  display.display();
  Serial.printf("OLED найден, адрес 0x%02X\n", addr);
  return true;
}

// ================== SETUP / LOOP ==================
void setup() {
  // всё выключено с первой секунды
  pinMode(PIN_PUMP, OUTPUT);      digitalWrite(PIN_PUMP, LOW);
  pinMode(PIN_MIST, OUTPUT);      digitalWrite(PIN_MIST, LOW);
  pinMode(PIN_WATER_PWR, OUTPUT); digitalWrite(PIN_WATER_PWR, LOW);
  ledcAttach(PIN_LED, 5000, 8);   ledcWrite(PIN_LED, 0);
  ledcAttach(PIN_FAN, 10000, 8);  ledcWrite(PIN_FAN, 0);

  Serial.begin(115200);
  delay(500);
  Serial.println("\n=== Greenhouse SCADA - ESP32 ===");

  checkDht();
  oledOk = setupOled();

  topicTelemetry = String(TOPIC_PREFIX) + "/telemetry";
  topicControl   = String(TOPIC_PREFIX) + "/control";
  topicStatus    = String(TOPIC_PREFIX) + "/status";

  WiFi.mode(WIFI_STA);
  // Пониженная мощность передатчика: меньше всплески тока при отправке данных,
  // меньше просадка 3.3V -> LED-лента не мигает. Если Wi-Fi стал рваться,
  // поднимите до WIFI_POWER_15dBm (по умолчанию было 19.5 dBm).
  WiFi.setTxPower(WIFI_POWER_11dBm);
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

  if (now - lastDht >= DHT_PERIOD_MS) {
    lastDht = now;
    readDht();
  }

  if (now - lastSensors >= SENSOR_PERIOD_MS) {
    lastSensors = now;
    readSensors();
    if (autoMode) autoClimate(); else manualClimate();
    updateDisplay();
  }

  // Дисплей не нашёлся при запуске (плохой контакт, просадка питания) - ищем снова раз в 15 с.
  static unsigned long lastOledTry = 0;
  if (!oledOk && now - lastOledTry >= 15000) {
    lastOledTry = now;
    oledOk = setupOled();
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