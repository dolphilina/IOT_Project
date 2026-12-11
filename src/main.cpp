#include <Arduino.h>
#include <WiFi.h>
#include <Preferences.h>
#include <PubSubClient.h>
#include <ArduinoJson.h>
#include <Wire.h>
#include <Adafruit_GFX.h>
#include <Adafruit_SSD1306.h>
#include <DHT.h>
#include <time.h>

// ================== 1. WI-FI (только 2.4 ГГц!) ==================
// Сеть из secrets.h - встроенная запасная. Остальные сети добавляются с сайта
// (Настройки -> Сети Wi-Fi для ESP32) и хранятся в памяти платы.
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
const int WATER_EMPTY_RAW = 150;   // HW-038 сухой
const int WATER_FULL_RAW  = 1000;  // HW-038: 100% достигается раньше (было 1600)

// ================== 5. БЕЗОПАСНОСТЬ И ВРЕМЯ ==================
// Насос мощный: одна порция = один короткий рывок. В авто за цикл полива - одна порция,
// потом пауза PUMP_CYCLE_PAUSE_MS. С сайта порция подаётся кнопкой "Подать порцию воды".
const unsigned long PUMP_PULSE_MS       = 1000;              // длина порции, мс
const unsigned long PUMP_LIGHT_LEAD_MS  = 400;               // лампа гаснет за 0.4 с до насоса
const unsigned long PUMP_SOAK_MS        = 60000;             // пауза между импульсами (впитывание)
const int           PUMP_MAX_PULSES     = 1;                 // порций за цикл авто-полива
const unsigned long MIST_ON_MS  = 30000;  // увлажнитель в авто: работает 30 с
const unsigned long MIST_OFF_MS = 10000;  // ...и отдыхает 10 с. 0 = работает без пауз
const int           MIST_BAND   = 10;     // увлажняет до humMin + 10%
const unsigned long FAN_MIN_SWITCH_MS = 15000;  // вентилятор в авто не переключается чаще раза в 15 с
const unsigned long SENSOR_PERIOD_MS    = 2500;
const unsigned long TELEMETRY_PERIOD_MS = 5000;
const unsigned long DISPLAY_PERIOD_MS   = 500;

// Wi-Fi: поиск не блокирует работу. Пока идёт поиск, на экране только он,
// в остальное время - обычные показатели (теплица работает и без интернета).
const unsigned long WIFI_SCAN_TIMEOUT_MS    = 15000;
const unsigned long WIFI_CONNECT_TIMEOUT_MS = 12000;  // на одну сеть
const unsigned long WIFI_RETRY_MS           = 60000;  // повторный поиск, если не подключились

// ================== УСТАВКИ (приходят с сайта, это значения по умолчанию) ==================
struct Thresholds {
  float tempMin = 20, tempMax = 27;
  float humMin = 30, humMax = 50;
  float soilMin = 35, soilMax = 55;
  float lightMin = 40, waterMinSafe = 15;
  // Расписание лампы и пауза полива. Меняются с сайта, в том числе кнопкой
  // "Применить к авто" в карточке растения.
  int   lampFrom = 8, lampTo = 22;   // лампа горит с lampFrom:00 до lampTo:00
  float waterPauseH = 0.5;           // не чаще одной порции воды за столько часов
} th;

struct Actuators { bool pump = false, humidifier = false, light = false, fan = false; };
Actuators manualCmd;   // команды с сайта (ручной режим)
Actuators out;         // что реально включено

// ================== ОБЪЕКТЫ ==================
DHT dht(PIN_DHT, DHT11);
Adafruit_SSD1306 display(128, 64, &Wire, -1);
WiFiClient wifiClient;
PubSubClient mqtt(wifiClient);
Preferences prefs;
String topicTelemetry, topicControl, topicStatus, topicCmd, topicCmdAck, topicWifiSet, topicWifiList;

// ================== СОСТОЯНИЕ ==================
float airTemp = NAN, airHum = NAN;
bool dhtOk = false, oledOk = false;
int soilRaw = 0, waterRaw = 0;
int soilPct = 0, waterPct = 0, lightPct = 0;
bool autoMode = true;

bool fanWanted = false, mistWanted = false, lightWanted = false;

unsigned long lastSensors = 0, lastTelemetry = 0, lastMqttTry = 0, lastDisplay = 0;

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
  int h = ti.tm_hour;
  if (th.lampFrom == th.lampTo) return false;
  if (th.lampFrom < th.lampTo) return h >= th.lampFrom && h < th.lampTo;
  return h >= th.lampFrom || h < th.lampTo;   // через полночь, например 20:00-06:00
}

// ================== НАСОС ==================
// Порция воды: сначала гасим лампу (насосу нужен весь ток), через 0.4 с включаем насос
// на PUMP_PULSE_MS, потом всё возвращается как было.
enum PumpState { PUMP_IDLE, PUMP_PREP, PUMP_RUN };
PumpState pumpState = PUMP_IDLE;
unsigned long pumpT = 0, pumpDur = 0, lastPulseEnd = 0, lastCycleEnd = 0;
bool wateringCycle = false, everCycled = false;
int pulses = 0;

bool requestPump(unsigned long durationMs) {
  if (lowWater() || pumpState != PUMP_IDLE) return false;
  pumpState = PUMP_PREP;
  pumpDur = durationMs;
  pumpT = millis();
  return true;
}

void stopPump() {
  if (pumpState == PUMP_RUN) lastPulseEnd = millis();
  pumpState = PUMP_IDLE;
}

void updatePump() {
  unsigned long now = millis();
  if (pumpState == PUMP_PREP && now - pumpT >= PUMP_LIGHT_LEAD_MS) {
    if (lowWater()) { pumpState = PUMP_IDLE; return; }
    pumpState = PUMP_RUN;
    pumpT = now;
    Serial.println("Насос: порция воды");
  } else if (pumpState == PUMP_RUN && (now - pumpT >= pumpDur || lowWater())) {
    stopPump();
  }
}

void autoPump() {
  unsigned long now = millis();
  if (lowWater()) { wateringCycle = false; return; }

  unsigned long pauseMs = (unsigned long)(th.waterPauseH * 3600000.0f);
  bool pauseOver = !everCycled || now - lastCycleEnd > pauseMs;
  if (!wateringCycle && soilPct < th.soilMin && pauseOver) {
    wateringCycle = true;
    pulses = 0;
  }
  if (wateringCycle && pumpState == PUMP_IDLE && (soilPct >= th.soilMax || pulses >= PUMP_MAX_PULSES)) {
    wateringCycle = false;
    everCycled = true;
    lastCycleEnd = now;
  }
  if (wateringCycle && pumpState == PUMP_IDLE && (pulses == 0 || now - lastPulseEnd >= PUMP_SOAK_MS)) {
    if (requestPump(PUMP_PULSE_MS)) pulses++;
  }
}

// ================== АВТОМАТИКА (как на сайте) ==================
// Причины включить вентилятор (с гистерезисом), сбрасываются при входе в авто.
bool fanForHeat = false, fanForHumidity = false;

void resetAutoState() {
  fanForHeat = fanForHumidity = false;
  fanWanted = mistWanted = false;
}

void autoClimate() {
  // В авто фитолампа горит по расписанию.
  lightWanted = lampHoursNow();

  if (!dhtOk) {                       // без датчика не знаем климат - ничего не включаем
    resetAutoState();
    return;
  }

  if (airTemp > th.tempMax) fanForHeat = true;
  else if (airTemp <= th.tempMax - 2) fanForHeat = false;
  if (airHum > th.humMax) fanForHumidity = true;
  else if (airHum <= th.humMax - 5) fanForHumidity = false;

  // Приоритет у лампы: из-за влажности вентилятор работает только когда лампа выключена.
  // При перегреве (выше tempMax) вентилятор включается всегда.
  fanWanted = fanForHeat || (fanForHumidity && !lightWanted);

  if (airHum < th.humMin) mistWanted = true;
  else if (airHum >= th.humMin + MIST_BAND) mistWanted = false;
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
  unsigned long now = millis();
  // В авто туман работает циклами MIST_ON_MS / MIST_OFF_MS, чтобы не залить теплицу.
  // В ручном режиме - непрерывно, пока включён тумблер на сайте.
  bool mistPulse = !autoMode || MIST_OFF_MS == 0 ||
                   (now % (MIST_ON_MS + MIST_OFF_MS)) < MIST_ON_MS;
  bool pumpBusy = pumpState != PUMP_IDLE;   // готовим насос или он работает

  out.pump       = pumpState == PUMP_RUN;
  out.humidifier = mistWanted && mistPulse && !out.pump;  // уровень воды не влияет
  out.light      = lightWanted && !pumpBusy;               // лампа уступает ток насосу
  updateLightModel();                                      // освещённость рассчитывается по фитолампе

  // Вентилятор: выключается сразу, а в авто включается не раньше чем через
  // FAN_MIN_SWITCH_MS после прошлого переключения, чтобы не дёргался на границе порогов.
  bool fanTarget = fanWanted && !out.humidifier;
  static unsigned long fanChangedAt = 0;
  if (fanTarget != out.fan && (!fanTarget || !autoMode || now - fanChangedAt >= FAN_MIN_SWITCH_MS)) {
    out.fan = fanTarget;
    fanChangedAt = now;
    Serial.printf("Вентилятор: %s (%s)\n", out.fan ? "ВКЛ" : "ВЫКЛ", autoMode ? "авто" : "команда с сайта");
  }

  // Что-то переключилось - сразу сообщаем сайту, не ждём 5 с.
  static Actuators prev;
  if (prev.pump != out.pump || prev.humidifier != out.humidifier || prev.light != out.light || prev.fan != out.fan) {
    prev = out;
    lastTelemetry = 0;
  }

  // Все выходы - простые цифровые HIGH/LOW, без ШИМ.
  digitalWrite(PIN_PUMP, out.pump ? HIGH : LOW);
  digitalWrite(PIN_MIST, out.humidifier ? HIGH : LOW);
  digitalWrite(PIN_LED,  out.light ? HIGH : LOW);
  digitalWrite(PIN_FAN,  out.fan ? HIGH : LOW);
}

// ================== СЕТИ WI-FI (хранятся в памяти платы) ==================
const int MAX_NETS = 6;
String netSsid[MAX_NETS], netPass[MAX_NETS];
int netCount = 0;

void loadNetworks() {
  prefs.begin("wifi", true);
  netCount = constrain(prefs.getInt("n", 0), 0, MAX_NETS);
  for (int i = 0; i < netCount; i++) {
    netSsid[i] = prefs.getString(("s" + String(i)).c_str(), "");
    netPass[i] = prefs.getString(("p" + String(i)).c_str(), "");
  }
  prefs.end();
  Serial.printf("Сохранённых сетей Wi-Fi: %d (+ встроенная из secrets.h)\n", netCount);
}

void saveNetworks() {
  prefs.begin("wifi", false);
  prefs.clear();
  prefs.putInt("n", netCount);
  for (int i = 0; i < netCount; i++) {
    prefs.putString(("s" + String(i)).c_str(), netSsid[i]);
    prefs.putString(("p" + String(i)).c_str(), netPass[i]);
  }
  prefs.end();
}

int findNetwork(const String& ssid) {
  for (int i = 0; i < netCount; i++) if (netSsid[i] == ssid) return i;
  return -1;
}

void addNetwork(const String& ssid, const String& pass) {
  int i = findNetwork(ssid);
  if (i < 0) {
    if (netCount == MAX_NETS) {              // места нет: убираем самую старую
      for (int k = 1; k < MAX_NETS; k++) { netSsid[k - 1] = netSsid[k]; netPass[k - 1] = netPass[k]; }
      netCount--;
    }
    i = netCount++;
  }
  netSsid[i] = ssid;
  netPass[i] = pass;
  saveNetworks();
  Serial.printf("Wi-Fi: сеть \"%s\" сохранена\n", ssid.c_str());
}

void removeNetwork(const String& ssid) {
  int i = findNetwork(ssid);
  if (i < 0) return;
  for (int k = i + 1; k < netCount; k++) { netSsid[k - 1] = netSsid[k]; netPass[k - 1] = netPass[k]; }
  netCount--;
  saveNetworks();
  Serial.printf("Wi-Fi: сеть \"%s\" удалена\n", ssid.c_str());
}

// Пароль по имени сети: сохранённые + встроенная из secrets.h. nullptr - сеть неизвестна.
const char* passwordFor(const String& ssid) {
  int i = findNetwork(ssid);
  if (i >= 0) return netPass[i].c_str();
  if (ssid == WIFI_SSID) return WIFI_PASS;
  return nullptr;
}

// ================== WI-FI: поиск без блокировки ==================
enum WifiState { WS_WAIT, WS_SCANNING, WS_CONNECTING, WS_CONNECTED };
WifiState wifiState = WS_WAIT;
unsigned long wifiSince = 0;
String candSsid[MAX_NETS + 1];
int candCount = 0, candPos = 0;
String wifiInfo = "";     // что сейчас ищем - для экрана

bool wifiSearching() { return wifiState == WS_SCANNING || wifiState == WS_CONNECTING; }

void wifiStartScan() {
  WiFi.disconnect();
  WiFi.scanDelete();
  WiFi.scanNetworks(true);               // async: loop продолжает работать
  wifiState = WS_SCANNING;
  wifiSince = millis();
  wifiInfo = "scanning networks";
  Serial.println("Wi-Fi: ищу сети...");
}

void wifiTryCandidate() {
  const String& ssid = candSsid[candPos];
  WiFi.begin(ssid.c_str(), passwordFor(ssid));
  wifiState = WS_CONNECTING;
  wifiSince = millis();
  wifiInfo = ssid;
  Serial.printf("Wi-Fi: подключаюсь к \"%s\" (%d/%d)\n", ssid.c_str(), candPos + 1, candCount);
}

void wifiGiveUp(const char* why) {
  WiFi.disconnect();
  wifiState = WS_WAIT;
  wifiSince = millis();
  Serial.printf("Wi-Fi: %s, следующая попытка через %lu с (работаю автономно)\n", why, WIFI_RETRY_MS / 1000);
}

void publishWifiList();

void wifiTick() {
  unsigned long now = millis();
  bool up = WiFi.status() == WL_CONNECTED;

  switch (wifiState) {
    case WS_CONNECTED:
      if (!up) { Serial.println("Wi-Fi: связь потеряна"); wifiStartScan(); }
      break;

    case WS_WAIT:
      if (now - wifiSince >= WIFI_RETRY_MS) wifiStartScan();
      break;

    case WS_SCANNING: {
      int n = WiFi.scanComplete();
      if (n == WIFI_SCAN_RUNNING) {
        if (now - wifiSince > WIFI_SCAN_TIMEOUT_MS) { WiFi.scanDelete(); wifiGiveUp("поиск сетей завис"); }
        break;
      }
      // Известные сети из найденных, по убыванию сигнала (scanNetworks уже сортирует по RSSI).
      candCount = 0;
      for (int i = 0; i < n && candCount < MAX_NETS + 1; i++) {
        String s = WiFi.SSID(i);
        if (!passwordFor(s)) continue;
        bool dup = false;
        for (int k = 0; k < candCount; k++) if (candSsid[k] == s) dup = true;
        if (!dup) candSsid[candCount++] = s;
      }
      WiFi.scanDelete();
      if (candCount == 0) { wifiGiveUp(n < 0 ? "ошибка поиска" : "знакомых сетей рядом нет"); break; }
      candPos = 0;
      wifiTryCandidate();
      break;
    }

    case WS_CONNECTING:
      if (up) {
        wifiState = WS_CONNECTED;
        Serial.printf("Wi-Fi: подключено к \"%s\", IP %s\n", WiFi.SSID().c_str(), WiFi.localIP().toString().c_str());
        configTzTime("<+05>-5", "pool.ntp.org", "time.google.com");  // время Алматы
        lastMqttTry = 0;
      } else if (now - wifiSince > WIFI_CONNECT_TIMEOUT_MS) {
        WiFi.disconnect();
        if (++candPos < candCount) wifiTryCandidate();
        else wifiGiveUp("не удалось подключиться");
      }
      break;
  }
}

// ================== MQTT ==================
void handleControl(JsonDocument& doc) {
  const char* mode = doc["mode"] | "auto";
  bool newAuto = strcmp(mode, "auto") == 0;
  if (newAuto != autoMode) {
    autoMode = newAuto;
    wateringCycle = false;
    if (autoMode) { resetAutoState(); autoClimate(); }   // в авто - с чистого листа, без "наследства" ручного режима
    Serial.println(autoMode ? "Режим: АВТО" : "Режим: РУЧНОЙ");
  }

  JsonObject a = doc["actuators"];
  if (!a.isNull()) {
    // насос с сайта не переключается, а подаётся порциями (топик cmd)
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
    th.lampFrom     = constrain((int)(t["lampFrom"] | th.lampFrom), 0, 23);
    th.lampTo       = constrain((int)(t["lampTo"] | th.lampTo), 0, 24) % 24;
    th.waterPauseH  = constrain((float)(t["waterPauseH"] | th.waterPauseH), 0.1f, 168.0f);
  }
}

void publishCmdAck(const char* cmd, bool ok, const char* reason) {
  StaticJsonDocument<192> ack;
  ack["cmd"] = cmd;
  ack["ok"] = ok;
  if (reason) ack["reason"] = reason;
  char buf[192];
  size_t n = serializeJson(ack, buf);
  mqtt.publish(topicCmdAck.c_str(), (const uint8_t*)buf, n, false);
}

void handleCmd(JsonDocument& doc) {
  const char* cmd = doc["cmd"] | "";
  if (strcmp(cmd, "dose") == 0) {
    if (lowWater())                  publishCmdAck(cmd, false, "low_water");
    else if (pumpState != PUMP_IDLE) publishCmdAck(cmd, false, "busy");
    else { requestPump(PUMP_PULSE_MS); publishCmdAck(cmd, true, nullptr); }
  }
}

void handleWifiSet(JsonDocument& doc) {
  const char* action = doc["action"] | "";
  String ssid = doc["ssid"] | "";
  ssid.trim();
  if (ssid.length() == 0 || ssid.length() > 32) return;
  if (strcmp(action, "add") == 0) {
    String pass = doc["pass"] | "";
    if (pass.length() > 63) return;
    addNetwork(ssid, pass);
  } else if (strcmp(action, "remove") == 0) {
    removeNetwork(ssid);
  }
  publishWifiList();
}

void onMqttMessage(char* topic, byte* payload, unsigned int length) {
  StaticJsonDocument<1024> doc;
  if (deserializeJson(doc, payload, length)) return;
  if      (topicControl == topic) handleControl(doc);
  else if (topicCmd == topic)     handleCmd(doc);
  else if (topicWifiSet == topic) handleWifiSet(doc);
}

// Список сетей (только имена, без паролей) - сайт показывает его в настройках.
void publishWifiList() {
  if (!mqtt.connected()) return;
  StaticJsonDocument<768> doc;
  JsonArray arr = doc.createNestedArray("networks");
  JsonObject b = arr.createNestedObject();
  b["ssid"] = WIFI_SSID;
  b["builtin"] = true;
  for (int i = 0; i < netCount; i++) {
    if (netSsid[i] == WIFI_SSID) continue;
    JsonObject o = arr.createNestedObject();
    o["ssid"] = netSsid[i];
  }
  doc["current"] = WiFi.SSID();
  doc["rssi"] = WiFi.RSSI();
  char buf[768];
  size_t n = serializeJson(doc, buf);
  mqtt.publish(topicWifiList.c_str(), (const uint8_t*)buf, n, true);
}

void mqttReconnect() {
  if (wifiState != WS_CONNECTED || mqtt.connected() || pumpState != PUMP_IDLE) return;
  if (lastMqttTry && millis() - lastMqttTry < 10000) return;
  lastMqttTry = millis();

  String clientId = "esp32-gh-" + String((uint32_t)ESP.getEfuseMac(), HEX);
  Serial.print("MQTT подключение... ");
  if (mqtt.connect(clientId.c_str(), topicStatus.c_str(), 0, true, "offline")) {
    Serial.println("OK");
    mqtt.publish(topicStatus.c_str(), "online", true);
    mqtt.subscribe(topicControl.c_str());
    mqtt.subscribe(topicCmd.c_str());
    mqtt.subscribe(topicWifiSet.c_str());
    publishWifiList();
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
// Экран каждый раз очищается и рисуется целиком: либо поиск Wi-Fi, либо показатели.
void drawSearchScreen() {
  display.setCursor(0, 0);
  if (wifiState == WS_SCANNING) {
    display.println("Searching Wi-Fi...");
  } else {
    display.printf("Connecting %d/%d:\n", candPos + 1, candCount);
    display.println(wifiInfo.substring(0, 21));
  }
  // Список сохранённых сетей (встроенная из secrets.h + с сайта), до 4 строк
  display.println("Saved networks:");
  int shown = 0;
  display.printf("%c%s\n", wifiInfo == WIFI_SSID ? '>' : ' ', String(WIFI_SSID).substring(0, 20).c_str());
  shown++;
  for (int i = 0; i < netCount && shown < 4; i++) {
    if (netSsid[i] == WIFI_SSID) continue;
    display.printf("%c%s\n", wifiInfo == netSsid[i] ? '>' : ' ', netSsid[i].substring(0, 20).c_str());
    shown++;
  }
  int dots = (millis() / 500) % 4;
  display.setCursor(0, 56);
  for (int i = 0; i < dots; i++) display.print('.');
}

void drawMainScreen() {
  display.setCursor(0, 0);
  if (dhtOk) display.printf("T:%.1fC  H:%.0f%%\n", airTemp, airHum);
  else       display.println("T: --   H: --");
  display.printf("Soil:  %d%%\n", soilPct);
  display.printf("Water: %d%%%s\n", waterPct, lowWater() ? " LOW!" : "");
  display.printf("Light: %d%%\n", lightPct);
  display.printf("Mode: %s\n", autoMode ? "AUTO" : "MANUAL");
  display.printf("P%d M%d L%d F%d\n", out.pump, out.humidifier, out.light, out.fan);
  if (wifiState == WS_CONNECTED) {
    // имя сети, к которой подключены, + статус MQTT (M+ / M-)
    display.printf("%s M%c", WiFi.SSID().substring(0, 17).c_str(), mqtt.connected() ? '+' : '-');
  } else {
    unsigned long left = (WIFI_RETRY_MS - min(WIFI_RETRY_MS, millis() - wifiSince)) / 1000;
    display.printf("Offline, retry %lus", left);
  }
}

void updateDisplay() {
  if (!oledOk) return;
  display.clearDisplay();
  display.setTextSize(1);
  display.setTextColor(SSD1306_WHITE);
  if (wifiSearching()) drawSearchScreen();
  else                 drawMainScreen();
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
  display.println("Starting...");
  display.display();
  Serial.printf("OLED найден, адрес 0x%02X\n", addr);
  return true;
}

// ================== SETUP / LOOP ==================
void setup() {
  // всё выключено с первой секунды
  pinMode(PIN_PUMP, OUTPUT);      digitalWrite(PIN_PUMP, LOW);
  pinMode(PIN_MIST, OUTPUT);      digitalWrite(PIN_MIST, LOW);
  pinMode(PIN_LED, OUTPUT);       digitalWrite(PIN_LED, LOW);
  pinMode(PIN_FAN, OUTPUT);       digitalWrite(PIN_FAN, LOW);
  pinMode(PIN_WATER_PWR, OUTPUT); digitalWrite(PIN_WATER_PWR, LOW);

  Serial.begin(115200);
  delay(500);
  Serial.println("\n=== Greenhouse SCADA - ESP32 ===");

  checkDht();
  oledOk = setupOled();
  loadNetworks();

  String p = TOPIC_PREFIX;
  topicTelemetry = p + "/telemetry";
  topicControl   = p + "/control";
  topicStatus    = p + "/status";
  topicCmd       = p + "/cmd";
  topicCmdAck    = p + "/cmd/ack";
  topicWifiSet   = p + "/wifi/set";
  topicWifiList  = p + "/wifi/list";

  WiFi.mode(WIFI_STA);
  WiFi.setAutoReconnect(false);   // переподключением управляет wifiTick()
  // Пониженная мощность передатчика: меньше всплески тока при отправке данных,
  // меньше просадка 3.3V -> LED-лента не мигает. Если Wi-Fi стал рваться,
  // поднимите до WIFI_POWER_15dBm (по умолчанию было 19.5 dBm).
  WiFi.setTxPower(WIFI_POWER_11dBm);
  wifiStartScan();                // поиск идёт в фоне, setup не ждёт

  wifiClient.setConnectionTimeout(2000);  // нет интернета - не висим на подключении к брокеру
  mqtt.setServer(MQTT_HOST, MQTT_PORT);
  mqtt.setBufferSize(1024);               // команды сайта длиннее стандартных 256 байт
  mqtt.setSocketTimeout(3);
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
  }

  updatePump();
  if (autoMode) autoPump();
  applyOutputs();

  if (now - lastDisplay >= DISPLAY_PERIOD_MS) {
    lastDisplay = now;
    updateDisplay();
  }

  // Дисплей не нашёлся при запуске (плохой контакт, просадка питания) - ищем снова раз в 15 с.
  static unsigned long lastOledTry = 0;
  if (!oledOk && now - lastOledTry >= 15000) {
    lastOledTry = now;
    oledOk = setupOled();
  }

  wifiTick();
  mqttReconnect();
  mqtt.loop();

  if (now - lastTelemetry >= TELEMETRY_PERIOD_MS) {
    lastTelemetry = now;
    publishTelemetry();
  }
}
