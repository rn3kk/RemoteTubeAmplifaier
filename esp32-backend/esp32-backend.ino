// 0 - Wi-Fi (клиент), 1 - Ethernet на W5500 (для платы с Ethernet)
#define USE_ETHERNET 1

#if USE_ETHERNET
#include <ETH.h>
#else
#include <WiFi.h>
#endif
#include <Preferences.h>
#include <math.h>
#include <stdlib.h>
#include <SPI.h>
#include <LittleFS.h>
#include <WebServer.h>
#include "TciClient.h"
#include "AppLog.h"
#include "ControlLogic.h"
#include "SwitchLogic.h"
#include "Measurements.h"
#include "ProtectionPeaks.h"
#include "PttCooling.h"
#include "ScreenCalibration.h"
#include "CheckedPreferences.h"
#include <driver/gptimer.h>
#include <esp_timer.h>
#include <esp_system.h>
#include <driver/gpio.h>
#include <esp_intr_alloc.h>
#include <soc/gpio_struct.h>

// ---------- Настройки ----------
// Адрес в обоих вариантах выдаётся по DHCP, свою точку доступа плата не поднимает
const char *HOSTNAME = "tubeamp";
#if USE_ETHERNET
// Контроллер W5500 на SPI (Waveshare ESP32-S3-ETH)
const int ETH_SCK_PIN = 13;
const int ETH_MISO_PIN = 12;
const int ETH_MOSI_PIN = 11;
const int ETH_CS_PIN = 14;
const int ETH_IRQ_PIN = 10;
const int ETH_RST_PIN = 9;
const int ETH_W5500_ADDR = 1;
#else
// WIFI_SSID и WIFI_PASS задаются в secrets.h (в git не попадает):
//   const char *WIFI_SSID = "...";
//   const char *WIFI_PASS = "...";
#include "secrets.h"
#endif

// Шина сервоприводов Feetech STS3215 (полудуплексный UART, 1 Мбит/с)
const int SERVO_TX_PIN = 47;
const int SERVO_RX_PIN = 48;
const uint32_t SERVO_BAUD = 1000000;
const uint8_t SERVO_ID_CAP = 1;     // КПЕ
const uint8_t SERVO_ID_VARIO = 2;   // вариометр
const uint16_t SERVO_SPEED = 1500;  // шагов/с, 0 - максимальная
const uint8_t SERVO_ACC = 50;       // x100 шагов/с^2, 0 - максимальное
// КПЕ и вариометр: 190° = 180° рабочего хода + 10° запаса на проворот.
// 4096 шагов на оборот, поэтому 190° = 190*4096/360 = 2162 шага

// Перестройка КПЕ и вариометра по выбору частоты: PTT запрещён, пока приводы не встанут.
// Ручное движение в режиме настройки PTT не снимает - настройка идёт под несущей
const int SERVO_TOLERANCE = 20;               // шагов: допуск, при котором привод считается вставшим
const uint32_t SERVO_MOVE_TIMEOUT_MS = 5000;  // сколько ждать окончания перестройки
const uint32_t SERVO_CHECK_MS = 50;           // как часто проверять положение во время перестройки

// Один модуль на 8 реле с опторазвязкой.
// Все реле включаются уровнем RELAY_ACTIVE_LEVEL на входе.
// Пины под Waveshare ESP32-S3-ETH: GPIO33..37 заняты PSRAM (OPI), их использовать нельзя.
// Реле 1/2/3/4/5: GPIO38/39/40/41/42, реле 6: GPIO15. Реле 7 и 8 свободны.
const int RELAY_ACTIVE_LEVEL = LOW;
const int RELAY_POWER_PIN = 38;          // реле 1: включение 220 В усилителя
const int RELAY_SOFTSTART_PIN = 39;      // реле 2: плавный пуск (шунт пускового резистора)
const int RELAY_220V_TO_ANOD_PIN = 40;   // реле 3: питание 220 В анодного блока питания
const int RELAY_LF_BOOST_PIN = 41;       // реле 4: подстёжка конденсаторов НЧ
const int RELAY_3000V_TO_TUBE_PIN = 42;  // реле 5: подача анодного напряжения на лампу
const int PTT_MONITOR_PIN = 17;           // PC817, active LOW: transceiver request
const int RELAY_PTT_AVAILABLE_PIN = 15;  // реле 6: разрешение PTT (PTT_IS_AVAILABLE), NO в цепи запроса

// Версия API для файлов веб-страницы: страница сверяет её со своей и предупреждает о расхождении
const int WWW_API_VERSION = 18;

// Опрос включён по запросу; номиналы и полярность требуют стендовой проверки.
const bool MEASUREMENTS_ENABLED = true;
const MeasurementConfig measurementConfig = {
  1, 2,             // SDA, SCL
  0x41, 0x40,       // INA226, INA3221; семибитные I²C-адреса
  1, 2, 3,          // INA3221: анод, вторая сетка, указатель мощности
  0.05f, 0.39f, 20.0f, 470.0f, // Ом: предварительные номиналы
  1, 1, 1, 1        // полярность: требуется проверить на стенде
};
Measurements measurements;
const int INA_CRITICAL_PIN = 16;
struct MeasurementCalibration {
  float anodeOffset;
  float screenOffset;
  float gridOffset;
  float powerOffset;
  float screenIdle;
  uint32_t idleValid;
};
float powerScale = NAN;  // Вт/мкА; NAN означает, что коэффициент не задан.
MeasurementCalibration measurementCalibration = {};
MeasurementCalibration screenCalibrationRecovery = {};
bool screenCalibrationRecoveryAvailable = false;
bool screenCalibrationRetryAvailable = false;

TciSettings tciSettings;
bool tciAvailable = false;

// Переключатель БМЗ: отдельный контур привода ID 3, положения через 180°.
const uint8_t SERVO_ID_SWITCH = 3;
const int SWITCH_STEPS_PER_POS = 2048;    // одно положение БМЗ = 180° = пол-оборота привода
const int SWITCH_DIRECTION = -1;          // +1 - номер положения растёт с ростом счёта, -1 - наоборот
const int SWITCH_TOLERANCE = 20;          // шагов: допуск положения серво 0°
const uint16_t SWITCH_SERVO_SPEED = 0;    // 0 - максимальная скорость STS
const uint32_t SWITCH_MOVE_TIMEOUT_MS = 10000;
const uint32_t SWITCH_CHECK_MS = 50;
const int SWITCH_STABLE_READS = 3;
const int SWITCH_QUEUE_CAPACITY = 16;
const int PTT_RELEASE_MS = 30;   // пауза между снятием разрешения PTT и поворотом переключателя БМЗ

// Геркон положения 1: открытый коллектор на GND, INPUT_PULLUP.
#define SWITCH_HOME_ENABLED 1
#if SWITCH_HOME_ENABLED
const int SWITCH_HOME_PIN = 44;              // геркон положения 1
const int SWITCH_HOME_ACTIVE_LEVEL = LOW;    // замыкание на GND (открытый коллектор)
const uint32_t SWITCH_HOME_DEBOUNCE_MS = 50; // подавление дребезга датчика
const int SWITCH_HOME_STEP = SWITCH_STEPS_PER_POS; // шаг поиска 180°
const int SWITCH_HOME_SEARCH_LIMIT = 5 * 4096; // пять полных оборотов серво
#endif

// Входы от усилителя, активный уровень INPUT_ACTIVE_LEVEL (замыкание на GND или выход оптрона)
const int INPUT_PROTECTION_PIN = 43;  // сработала защита
const int INPUT_ACTIVE_LEVEL = LOW;
const uint32_t INPUT_DEBOUNCE_MS = 50;

// При выключении анодное и питание анодного БП снимаются сразу,
// 220 В остаётся для охлаждения ламп в течение COOLDOWN_MS.
const uint32_t COOLDOWN_MS = 240000;

// Последовательность включения: 220В -> плавный пуск SOFTSTART_MS (шунт пускового резистора)
// и питание анодного БП -> прогрев WARMUP_MS (управление и PTT заблокированы) ->
// анодное напряжение на лампу -> разрешение PTT.
const uint32_t SOFTSTART_MS = 10000;  // плавный пуск, 10 с
const uint32_t WARMUP_MS = 240000;

const uint32_t SERVO_POLL_MS = 1000;  // как часто опрашивать сервоприводы

const int TUNE_STEP_KHZ = 25;

// Диапазоны. Пока точка не настроена и не сохранена, положения сервоприводов
// (в шагах, 0..2162 = 190°) линейно интерполируются внутри диапазона от ...From до ...To
struct Band {
  const char *name;
  int fromKhz;
  int toKhz;
  int capFrom;
  int capTo;
  int varioFrom;
  int varioTo;
};

const Band BANDS[] = {
  {"190m", 1600, 1775, 0, 0, 0, 0},
  {"160m", 1800, 2000, 0, 200, 0, 200},
  {"100m", 2900, 3200, 200, 200, 200, 200},
  {"80m", 3500, 3800, 200, 450, 200, 450},
  {"40m", 7000, 7200, 450, 700, 450, 700},
  {"30m", 10100, 10150, 700, 800, 700, 800},
  {"20m", 14000, 14350, 800, 1100, 800, 1100},
  {"17m", 18075, 18175, 1100, 1250, 1100, 1250},
  {"15m", 21000, 21450, 1250, 1550, 1250, 1550},
  {"12m", 24900, 25000, 1550, 1650, 1550, 1650},
  {"10m", 28000, 29700, 1650, 2047, 1650, 2047},
};
const int BANDS_COUNT = sizeof(BANDS) / sizeof(BANDS[0]);

// Точка таблицы настройки: положения сервоприводов для частоты

// Запись о сохранённой точке во flash-памяти (NVS). Размер не менялся
// с появлением поля lf: раньше на его месте был байт выравнивания.
struct StoredPoint {
  uint16_t freqKhz;
  uint16_t cap;
  uint16_t vario;
  uint8_t sw;
  uint8_t lf;
};

const int MAX_POINTS = 256;
const char *PREFS_NAMESPACE = "tubeamp";
const char *PREFS_KEY_POINTS = "pts";

// Протокол Feetech SCS/STS
const uint8_t STS_INST_PING = 0x01;
const uint8_t STS_INST_READ = 0x02;
const uint8_t STS_INST_WRITE = 0x03;
const uint8_t STS_REG_ID = 5;
const uint8_t STS_REG_MIN_ANGLE = 9;  // ограничения угла, по 2 байта, EEPROM; оба 0 - многооборотный режим
const uint8_t STS_REG_MAX_ANGLE = 11;
const uint8_t STS_REG_MODE = 33;      // режим работы привода, EEPROM
const uint8_t STS_MODE_POSITION = 0;  // режим положения
const uint8_t STS_MODE_STEP = 3;      // шаговый режим; переход в него и обратно сбрасывает счёт оборотов
const uint8_t STS_REG_TORQUE = 40;    // удержание; после подачи питания на привод выключено
const uint8_t STS_REG_ACC = 41;       // далее подряд: положение, время, скорость
const uint8_t STS_REG_GOAL = 42;      // цель, 2 байта, знак в 15-м бите
const uint8_t STS_REG_LOCK = 55;      // 0 - запись в EEPROM разрешена; 1 - записи в регистры EEPROM
                                      // действуют только до выключения питания привода
const uint8_t STS_REG_POSITION = 56;  // текущее положение, 2 байта
const uint8_t STS_REG_MOVING = 66;    // 0 - остановлен, 1 - движется
const int STS_MAX_ID = 253;
const uint32_t STS_REPLY_TIMEOUT_MS = 5;

WebServer server(80);
Preferences prefs;
struct PowerHistoryRecord {
  uint32_t value;
  uint32_t inverse;
};
const uint32_t POWER_HISTORY_MAGIC = 0x50545410u;
const uint32_t POWER_HISTORY_ON = 1u;
const uint32_t POWER_HISTORY_COOLING = 2u;
bool powerHistoryStorageOk = false;
bool powerHistoryValid = false;
uint32_t powerHistoryFlags = 0;


Point points[MAX_POINTS];
int pointsCount = 0;

// -1 - положение ещё не задавалось
int currentFreqKhz = 0;
int currentCap = -1;
int currentVario = -1;
int currentSwitch = 0;  // подтверждённое положение БМЗ, 0 - не задано (только после приезда)
bool tuningMode = false;
ControlMode controlMode = ControlMode::Manual;
int autoAppliedFreqKhz = 0;
uint32_t pendingRadioRequest = 0;
int pendingRadioFreqKhz = 0;
uint32_t pendingRadioSince = 0;
uint32_t pendingRadioConnection = 0;
uint32_t pendingRadioGeneration = 0;
bool radioFrequencyFailed = false;
bool autoSwitchRecoveryPending = false;
uint32_t pttOffSince = 0;
bool setSwitch(int position);

enum AmpState { AMP_OFF, AMP_SOFTSTART, AMP_WARMUP, AMP_READY, AMP_COOLING };
AmpState ampState = AMP_OFF;
uint32_t ampStateSince = 0;
bool relayPower = false;
bool relaySoftstart = false;
bool relayAnodePsu = false;      // реле 3: питание анодного блока питания
bool relayHv = false;            // реле 5: анодное напряжение на лампе
bool relayPttAvailable = false;  // last reported relay 6 command
bool lfBoost = false;            // реле 4: подстёжка НЧ для текущей ячейки
bool lfSwitching = false;        // переключение подстёжки, PTT снят на время
bool protectionLatched = false;  // защита сработала, PTT запрещён до сброса с веб-страницы
uint16_t criticalCauses = 0;
bool criticalUnknown = false;
ProtectionPeaks protectionPeaks;
volatile uint64_t firstTripUs = 0;
volatile uint8_t protectionIsrReasons = 0;
volatile uint8_t pendingProtectionIsrReasons = 0;
volatile uint32_t protectionGeneration = 0;
bool protectionInterruptsReady = false;
int protectionInterruptCore = -1;
portMUX_TYPE protectionMux = portMUX_INITIALIZER_UNLOCKED;
volatile bool pttCommandActive = false;
volatile bool pttCommandStarted = false;
volatile bool pttCommandEnded = false;
volatile uint64_t pttCommandEndUs = 0;
bool pttMonitorReady = false;
bool screenCalibrationTimerReady = false;
PttCooling pttCooling;
ScreenCalibration screenCalibration;
gptimer_handle_t screenCalibrationTimer = nullptr;
volatile bool screenCalibrationTx = false;
volatile bool screenCalibrationTimedOut = false;
volatile bool screenCalibrationInputInterrupted = false;
volatile uint64_t screenCalibrationDeadlineUs = 0;
volatile uint64_t screenCalibrationTimerHeartbeatUs = 0;
bool screenCalibrationStorageFault = false;
uint32_t screenCalibrationGeneration = 0;
enum SwitchOperation { SWITCH_OP_IDLE, SWITCH_OP_HOME_ALIGN, SWITCH_OP_HOME_SCAN,
                       SWITCH_OP_HOME_CHECK, SWITCH_OP_MOVE, SWITCH_OP_ZERO };
enum SwitchCommandType { SWITCH_CMD_POSITION, SWITCH_CMD_NEXT, SWITCH_CMD_PREVIOUS,
                         SWITCH_CMD_HOME, SWITCH_CMD_ZERO };
struct SwitchCommand {
  SwitchCommandType type;
  int position;
};
SwitchCommand switchQueue[SWITCH_QUEUE_CAPACITY];
int switchQueueCount = 0;
SwitchOperation switchOperation = SWITCH_OP_IDLE;
bool switchMoving = false;
bool switchFailed = false;
bool switchHomeKnown = false;
bool switchHomePending = false;
bool switchHomeSearching = false;
bool switchHomeChecking = false;
bool switchHomeFailed = false;
bool switchHomeActive = false;
bool switchHomeSampleKnown = false;
bool switchHomeRaw = false;
bool switchShutdownReturnPending = false;
bool ampStartPending = false;
int switchTargetPosition = 0;
int switchGoal = 0;
int switchStepCount = 0;
int switchLastPosition = -1;
int switchHomeSearchedSteps = 0;
int switchMoveRemainingSegments = 0;
int switchMoveDirection = 0;
uint32_t switchHomeCheckSince = 0;
uint32_t switchOperationStart = 0;
uint32_t lastSwitchCheck = 0;
uint32_t switchHomeSince = 0;
int switchStableCount = 0;
bool switchLinkKnown = false;
const char *switchErrorText = "";

// Перестройка привода КПЕ или вариометра в положение выбранной частоты
struct Retune {
  uint8_t id;
  const char *name;  // для лога
  bool moving;       // едет в положение, PTT запрещён
  bool failed;       // не встал за SERVO_MOVE_TIMEOUT_MS, PTT запрещён до следующей перестройки
  int target;
};
Retune capRetune = {SERVO_ID_CAP, "cap", false, false, 0};
Retune varioRetune = {SERVO_ID_VARIO, "vario", false, false, 0};
uint32_t retuneStart = 0;
uint32_t lastRetuneCheck = 0;

// Вход с подавлением дребезга
struct Input {
  int pin;
  uint32_t debounceMs;
  bool active;
  bool raw;
  uint32_t since;
};
Input protectionInput = {INPUT_PROTECTION_PIN, INPUT_DEBOUNCE_MS, false, false, 0};

// Загрузка файлов веб-страницы через /api/www
File uploadFile;
String uploadName;
String uploadError;
int uploadCount = 0;

// Положения, прочитанные с сервоприводов; -1 - привод не отвечает
int servoCapPos = -1;
int servoVarioPos = -1;
int servoSwitchPos = -1;
uint32_t lastServoPoll = 0;

// Запасная страница: отдаётся, если файлов веб-страницы во flash нет
const char FALLBACK_HTML[] PROGMEM = R"HTML(<!DOCTYPE html>
<html lang="ru">
<head>
<meta charset="utf-8">
<meta name="viewport" content="width=device-width, initial-scale=1">
<title>Ламповый усилитель на базе УМ от Р-140</title>
<style>
  body { font-family: sans-serif; margin: 16px; background: #1b1d21; color: #e6e6e6; max-width: 640px; }
  button, input { font-size: 15px; margin: 8px 0; }
  #msg { margin-top: 12px; }
</style>
</head>
<body>
<h1>Файлы веб-страницы не загружены</h1>
<p>Загрузите файлы из папки <b>esp32-backend/data</b> проекта (index.html, app.js, style.css)
  или залейте их скриптом <b>tools/upload-www.sh</b>.</p>
<input type="file" id="files" multiple accept=".html,.js,.css,.svg,.ico,.png">
<br><button id="upload">Загрузить</button>
<div id="msg"></div>
<script>
document.getElementById('upload').onclick = function () {
  var files = document.getElementById('files').files;
  if (!files.length) return;
  var form = new FormData();
  for (var i = 0; i < files.length; i++) form.append('file', files[i], files[i].name);
  document.getElementById('msg').textContent = 'Загрузка...';
  fetch('/api/www', {method: 'POST', body: form}).then(function (r) {
    return r.json().then(function (j) {
      if (!r.ok) throw new Error(j.error || r.status);
      location.reload();
    });
  }).catch(function (e) { document.getElementById('msg').textContent = 'Ошибка: ' + e.message; });
};
</script>
</body>
</html>
)HTML";

const Band *findBand(int freqKhz) {
  for (int i = 0; i < BANDS_COUNT; i++) {
    const Band &b = BANDS[i];
    if (freqKhz >= b.fromKhz && freqKhz <= b.toKhz && (freqKhz - b.fromKhz) % TUNE_STEP_KHZ == 0)
      return &b;
  }
  return nullptr;
}

int interpolate(const Band &b, int freqKhz, int from, int to) {
  if (b.toKhz == b.fromKhz)
    return from;
  return map(freqKhz, b.fromKhz, b.toKhz, from, to);
}

// Положения по умолчанию для ещё не настроенной точки
void setDefaults(Point &p, const Band &b) {
  p.cap = interpolate(b, p.freqKhz, b.capFrom, b.capTo);
  p.vario = interpolate(b, p.freqKhz, b.varioFrom, b.varioTo);
  p.sw = 0;
  p.lf = 0;
  p.saved = false;
}

Point *findPoint(int freqKhz) {
  for (int i = 0; i < pointsCount; i++) {
    if (points[i].freqKhz == freqKhz)
      return &points[i];
  }
  return nullptr;
}

void buildPoints() {
  pointsCount = 0;
  for (int i = 0; i < BANDS_COUNT; i++) {
    const Band &b = BANDS[i];
    for (int f = b.fromKhz; f <= b.toKhz && pointsCount < MAX_POINTS; f += TUNE_STEP_KHZ) {
      Point &p = points[pointsCount++];
      p.freqKhz = f;
      setDefaults(p, b);
    }
  }
}

// Разбирает строку "частота;КПЕ;вариометр;БМЗ;подстёжка НЧ";
// последние два столбца могут отсутствовать - тогда БМЗ и подстёжка не заданы
bool parsePointLine(String line) {
  line.replace(',', ';');
  line.replace('\t', ';');
  int freq, cap, vario, sw = 0, lf = 0;
  if (sscanf(line.c_str(), "%d;%d;%d;%d;%d", &freq, &cap, &vario, &sw, &lf) < 3)
    return false;
  Point *p = findPoint(freq);
  if (!p)
    return false;
  p->cap = constrain(cap, 0, TUNE_POS_MAX);
  p->vario = constrain(vario, 0, TUNE_POS_MAX);
  p->sw = sw >= 1 && sw <= SWITCH_POSITIONS ? sw : 0;
  p->lf = lf == 1 ? 1 : 0;
  p->saved = true;
  return true;
}

String pointsCsv() {
  String csv = "# частота кГц;КПЕ;вариометр;БМЗ;подстёжка НЧ (КПЕ и вариометр 0..2162 = 190°, БМЗ - номер положения, подстёжка 0/1)\n";
  for (int i = 0; i < pointsCount; i++) {
    const Point &p = points[i];
    if (p.saved)
      csv += String(p.freqKhz) + ";" + String(p.cap) + ";" + String(p.vario) + ";" + String(p.sw) + ";" + String(p.lf) + "\n";
  }
  return csv;
}

void loadSavedPoints() {
  static StoredPoint stored[MAX_POINTS];
  size_t len = prefs.getBytesLength(PREFS_KEY_POINTS);
  if (len == 0 || len > sizeof(stored) || len % sizeof(StoredPoint) != 0)
    return;
  prefs.getBytes(PREFS_KEY_POINTS, stored, len);
  int count = len / sizeof(StoredPoint);
  for (int i = 0; i < count; i++) {
    Point *p = findPoint(stored[i].freqKhz);
    if (!p)
      continue;
    p->cap = constrain(stored[i].cap, 0, TUNE_POS_MAX);
    p->vario = constrain(stored[i].vario, 0, TUNE_POS_MAX);
    p->sw = stored[i].sw <= SWITCH_POSITIONS ? stored[i].sw : 0;
    p->lf = stored[i].lf == 1 ? 1 : 0;
    p->saved = true;
  }
  appLogPrintf("Loaded %d saved points\n", count);
}

bool storeSavedPoints() {
  static StoredPoint stored[MAX_POINTS];
  int count = 0;
  for (int i = 0; i < pointsCount; i++) {
    const Point &p = points[i];
    if (p.saved)
      stored[count++] = {p.freqKhz, p.cap, p.vario, p.sw, p.lf};
  }
  if (count == 0) {
    prefs.remove(PREFS_KEY_POINTS);
    return true;
  }
  size_t len = count * sizeof(StoredPoint);
  return prefs.putBytes(PREFS_KEY_POINTS, stored, len) == len;
}

bool parseTciSettings(String host, const String &port, const String &enabled, TciSettings &result) {
  host.trim();
  if (enabled != "0" && enabled != "1")
    return false;
  if (port.length() == 0 || port.length() > 5)
    return false;
  for (unsigned i = 0; i < port.length(); ++i) {
    if (port[i] < '0' || port[i] > '9')
      return false;
  }
  const unsigned long number = strtoul(port.c_str(), nullptr, 10);
  if (number == 0 || number > 65535)
    return false;
  if (host.length() > 15 || (enabled == "1" && host.isEmpty()))
    return false;
  if (!host.isEmpty()) {
    IPAddress address;
    if (!address.fromString(host) || address.toString() != host || address[0] == 0 || address[0] >= 224)
      return false;
  }
  result = TciSettings{};
  host.toCharArray(result.host, sizeof(result.host));
  result.port = static_cast<uint16_t>(number);
  result.enabled = enabled == "1";
  return true;
}

void loadTciSettings() {
  const String stored = prefs.getString("tci", "");
  const int first = stored.indexOf(';');
  const int second = stored.indexOf(';', first + 1);
  if (first < 0 || second < 0)
    return;
  if (!parseTciSettings(stored.substring(first + 1, second), stored.substring(second + 1),
                        stored.substring(0, first), tciSettings))
    appLogPrintf("TCI: invalid saved settings, connection disabled");
}

// Отправляет пакет приводу. Если нужен ответ - ждёт его и кладёт данные ответа в reply,
// возвращает их длину или -1, если привод не ответил
int stsTransfer(uint8_t id, uint8_t inst, const uint8_t *params, uint8_t paramsLen,
                bool wantReply = false, uint8_t *reply = nullptr, uint8_t replyMax = 0) {
  uint8_t packet[32];
  uint8_t n = 0;
  packet[n++] = 0xFF;
  packet[n++] = 0xFF;
  packet[n++] = id;
  packet[n++] = paramsLen + 2;  // инструкция + параметры + контрольная сумма
  packet[n++] = inst;
  for (uint8_t i = 0; i < paramsLen && n < sizeof(packet) - 1; i++)
    packet[n++] = params[i];
  uint8_t sum = 0;
  for (uint8_t i = 2; i < n; i++)
    sum += packet[i];
  packet[n++] = ~sum;

  while (Serial1.available())
    Serial1.read();
  Serial1.write(packet, n);
  Serial1.flush();
  if (!wantReply) {
    // ответ привода (и эхо своей посылки на общей линии) не разбираем
    delay(2);
    while (Serial1.available())
      Serial1.read();
    return 0;
  }

  uint8_t buf[64];
  int got = 0;
  uint32_t start = millis();
  while (millis() - start < STS_REPLY_TIMEOUT_MS && got < (int)sizeof(buf)) {
    if (Serial1.available())
      buf[got++] = Serial1.read();
  }
  // при подключении через резистор на общую линию первым приходит эхо своей посылки
  int from = got >= n && memcmp(buf, packet, n) == 0 ? n : 0;
  // ответ: FF FF ID LEN ERR данные... CHK, где LEN = длина данных + 2
  for (int i = from; i + 5 < got; i++) {
    if (buf[i] != 0xFF || buf[i + 1] != 0xFF || buf[i + 2] != id)
      continue;
    int len = buf[i + 3];
    if (len < 2 || i + 4 + len > got)
      continue;
    uint8_t check = 0;
    for (int k = i + 2; k < i + 3 + len; k++)
      check += buf[k];
    if ((uint8_t)~check != buf[i + 3 + len])
      continue;
    int dataLen = min(len - 2, (int)replyMax);
    if (reply)
      memcpy(reply, &buf[i + 5], dataLen);
    return dataLen;
  }
  return -1;
}

void stsWriteByte(uint8_t id, uint8_t reg, uint8_t value) {
  uint8_t params[2] = {reg, value};
  stsTransfer(id, STS_INST_WRITE, params, sizeof(params));
}

bool stsPing(uint8_t id) {
  return stsTransfer(id, STS_INST_PING, nullptr, 0, true) >= 0;
}

void stsWriteWord(uint8_t id, uint8_t reg, int value) {
  uint8_t params[3] = {reg, lowByte(value), highByte(value)};
  stsTransfer(id, STS_INST_WRITE, params, sizeof(params));
}

// Два байта из регистра привода (0..65535) или -1, если он не ответил
int stsReadWord(uint8_t id, uint8_t reg) {
  uint8_t params[2] = {reg, 2};
  uint8_t data[2];
  if (stsTransfer(id, STS_INST_READ, params, sizeof(params), true, data, sizeof(data)) != 2)
    return -1;
  return data[0] | (data[1] << 8);
}

// Текущее положение привода или -1, если он не ответил
int stsReadPosition(uint8_t id) {
  return stsReadWord(id, STS_REG_POSITION);
}

// Значение со знаком в 15-м бите (цель положения)
int stsDecodeSigned(int raw) {
  return (raw & 0x8000) ? -(raw & 0x7FFF) : raw;
}

// Байт из регистра привода или -1, если он не ответил
int stsReadByte(uint8_t id, uint8_t reg) {
  uint8_t params[2] = {reg, 1};
  uint8_t data[1];
  if (stsTransfer(id, STS_INST_READ, params, sizeof(params), true, data, sizeof(data)) != 1)
    return -1;
  return data[0];
}

// Цель положения; в многооборотном режиме может быть отрицательной, знак передаётся 15-м битом
void setServoPositionAtSpeed(uint8_t id, int position, uint16_t speed) {
  int goal = abs(position) | (position < 0 ? 0x8000 : 0);
  uint8_t params[8] = {
    STS_REG_ACC,
    SERVO_ACC,
    lowByte(goal), highByte(goal),
    0, 0,  // время не задаём - движение по скорости
    lowByte(speed), highByte(speed),
  };
  stsTransfer(id, STS_INST_WRITE, params, sizeof(params));
}

void setServoPosition(uint8_t id, int position) {
  setServoPositionAtSpeed(id, position, SERVO_SPEED);
}

void moveServos(int cap, int vario) {
  cap = constrain(cap, 0, TUNE_POS_MAX);
  vario = constrain(vario, 0, TUNE_POS_MAX);
  if (cap != currentCap)
    setServoPosition(SERVO_ID_CAP, cap);
  if (vario != currentVario)
    setServoPosition(SERVO_ID_VARIO, vario);
  currentCap = cap;
  currentVario = vario;
}

void IRAM_ATTR releasePttCommand();

bool storePowerHistory(uint32_t flags) {
  if (!powerHistoryStorageOk)
    return false;
  if (powerHistoryValid && powerHistoryFlags == flags)
    return true;
  const PowerHistoryRecord record = { POWER_HISTORY_MAGIC | flags, ~(POWER_HISTORY_MAGIC | flags) };
  PowerHistoryRecord check = {};
  if (prefs.putBytes("power_history", &record, sizeof(record)) != sizeof(record) ||
      prefs.getBytes("power_history", &check, sizeof(check)) != sizeof(check) ||
      check.value != record.value || check.inverse != record.inverse) {
    portENTER_CRITICAL(&protectionMux);
    GPIO.out_w1ts = BIT(RELAY_PTT_AVAILABLE_PIN);
    GPIO.out1_w1ts.val = BIT(RELAY_3000V_TO_TUBE_PIN - 32);
    releasePttCommand();
    powerHistoryStorageOk = false;
    portEXIT_CRITICAL(&protectionMux);
    relayHv = false;
    pttCooling.markUnknown();
    return false;
  }
  powerHistoryFlags = flags;
  powerHistoryValid = true;
  return true;
}

bool loadPowerHistory() {
  PowerHistoryRecord record = {};
  if (prefs.getBytesLength("power_history") != sizeof(record) ||
      prefs.getBytes("power_history", &record, sizeof(record)) != sizeof(record) ||
      (record.value & ~3u) != POWER_HISTORY_MAGIC || record.inverse != ~record.value)
    return false;
  powerHistoryFlags = record.value & 3u;
  powerHistoryValid = true;
  return true;
}


const uint8_t PROTECTION_CAUSE_CRITICAL_GPIO = 0x01;
const uint8_t PROTECTION_CAUSE_EXTERNAL_GPIO = 0x02;
const uint16_t PROTECTION_CAUSE_GPIO16 = 1u << 14;
const uint16_t PROTECTION_CAUSE_GPIO43 = 1u << 15;

// Caller holds protectionMux. Record the commanded release after the GPIO
// write, so cooling never starts before the output was deasserted.
void IRAM_ATTR releasePttCommand() {
  GPIO.out_w1ts = BIT(RELAY_PTT_AVAILABLE_PIN);
  if (pttCommandActive) {
    pttCommandActive = false;
    pttCommandEndUs = static_cast<uint64_t>(esp_timer_get_time());
    pttCommandEnded = true;
  }
}

bool IRAM_ATTR screenCalibrationTimerISR(gptimer_handle_t, const gptimer_alarm_event_data_t *, void *) {
  portENTER_CRITICAL_ISR(&protectionMux);
  screenCalibrationTimerHeartbeatUs = static_cast<uint64_t>(esp_timer_get_time());
  if (screenCalibrationTx && screenCalibrationTimerHeartbeatUs >= screenCalibrationDeadlineUs) {
    screenCalibrationTimedOut = true;
    screenCalibrationTx = false;
    releasePttCommand();
  }
  portEXIT_CRITICAL_ISR(&protectionMux);
  return false;
}

bool initializeScreenCalibrationTimer() {
  gptimer_config_t config = {};
  config.clk_src = GPTIMER_CLK_SRC_DEFAULT;
  config.direction = GPTIMER_COUNT_UP;
  config.resolution_hz = 1000000;
  if (gptimer_new_timer(&config, &screenCalibrationTimer) != ESP_OK) return false;
  gptimer_event_callbacks_t callbacks = {};
  callbacks.on_alarm = screenCalibrationTimerISR;
  gptimer_alarm_config_t alarm = {};
  alarm.alarm_count = 10000;
  alarm.reload_count = 0;
  alarm.flags.auto_reload_on_alarm = true;
  return gptimer_register_event_callbacks(screenCalibrationTimer, &callbacks, nullptr) == ESP_OK &&
      gptimer_set_alarm_action(screenCalibrationTimer, &alarm) == ESP_OK &&
      gptimer_enable(screenCalibrationTimer) == ESP_OK &&
      gptimer_start(screenCalibrationTimer) == ESP_OK;
}

void IRAM_ATTR criticalProtectionISR(void *) {
  portENTER_CRITICAL_ISR(&protectionMux);
  GPIO.out_w1ts = BIT(RELAY_PTT_AVAILABLE_PIN);
  GPIO.out1_w1ts.val = BIT(RELAY_3000V_TO_TUBE_PIN - 32);
  releasePttCommand();
  if (!protectionIsrReasons) firstTripUs = esp_timer_get_time();
  protectionIsrReasons |= PROTECTION_CAUSE_CRITICAL_GPIO;
  pendingProtectionIsrReasons |= PROTECTION_CAUSE_CRITICAL_GPIO;
  ++protectionGeneration;
  portEXIT_CRITICAL_ISR(&protectionMux);
}

void IRAM_ATTR externalProtectionISR(void *) {
  portENTER_CRITICAL_ISR(&protectionMux);
  GPIO.out_w1ts = BIT(RELAY_PTT_AVAILABLE_PIN);
  GPIO.out1_w1ts.val = BIT(RELAY_3000V_TO_TUBE_PIN - 32);
  releasePttCommand();
  if (!protectionIsrReasons) firstTripUs = esp_timer_get_time();
  protectionIsrReasons |= PROTECTION_CAUSE_EXTERNAL_GPIO;
  pendingProtectionIsrReasons |= PROTECTION_CAUSE_EXTERNAL_GPIO;
  ++protectionGeneration;
  portEXIT_CRITICAL_ISR(&protectionMux);
}

void IRAM_ATTR pttMonitorISR(void *) {
  portENTER_CRITICAL_ISR(&protectionMux);
  if (screenCalibrationTx) {
    screenCalibrationInputInterrupted = true;
    releasePttCommand();
  } else if ((GPIO.in & BIT(PTT_MONITOR_PIN)) != 0) {
    releasePttCommand();
  }
  portEXIT_CRITICAL_ISR(&protectionMux);
}

bool initializePttMonitor() {
  pinMode(PTT_MONITOR_PIN, INPUT_PULLUP);
  if (!protectionInterruptsReady)
    return false;
  esp_err_t result = gpio_set_intr_type((gpio_num_t)PTT_MONITOR_PIN, GPIO_INTR_ANYEDGE);
  if (result == ESP_OK)
    result = gpio_isr_handler_add((gpio_num_t)PTT_MONITOR_PIN, pttMonitorISR, nullptr);
  if (result != ESP_OK) {
    gpio_intr_disable((gpio_num_t)PTT_MONITOR_PIN);
    return false;
  }
  return true;
}

void updatePttCooling() {
  portENTER_CRITICAL(&protectionMux);
  const bool active = pttCommandActive;
  const bool started = pttCommandStarted;
  const bool ended = pttCommandEnded;
  const uint64_t endUs = pttCommandEndUs;
  pttCommandStarted = false;
  pttCommandEnded = false;
  portEXIT_CRITICAL(&protectionMux);
  // Off time without commanded fan power is not cooling.
  if (!relayPower) {
    pttCooling.markUnknown();
    return;
  }
  const uint32_t nowMs = millis();
  if (active) {
    pttCooling.setTxActive();
  } else if (ended) {
    pttOffSince = static_cast<uint32_t>(endUs / 1000ULL);
    if (started)
      pttCooling.setTxActive();
    // Round up so a partial millisecond cannot shorten physical cooling.
    const uint32_t coolingEndMs = static_cast<uint32_t>(endUs / 1000ULL + (endUs % 1000ULL != 0));
    pttCooling.setTxInactive(coolingEndMs);
  } else {
    pttCooling.setTxInactive(nowMs);
    pttCooling.beginConservativeCooling(nowMs);
  }
  const uint32_t remaining = pttCooling.remainingMs(nowMs);
  // Only the main task can command TX on; the ISR can only turn it off.
  // Persisting this transition outside the mux cannot start a transmission.
  if (!active && remaining == 0 && ampState != AMP_COOLING &&
      (powerHistoryFlags & POWER_HISTORY_COOLING) != 0) {
    if (!storePowerHistory(POWER_HISTORY_ON))
      appLogPrintf("amp: failed to clear cooling history; PTT inhibited");
  }
}

bool initializeCriticalProtectionInterrupts() {
  // GPIO ISR service вызывается на ядре, где он установлен. Сброс выполняется
  // на том же ядре, чтобы ISR не мог находиться между очисткой статуса и вызовом.
  protectionInterruptCore = xPortGetCoreID();
  if ((GPIO.in & BIT(INA_CRITICAL_PIN)) == 0) {
    protectionIsrReasons |= PROTECTION_CAUSE_CRITICAL_GPIO;
    pendingProtectionIsrReasons |= PROTECTION_CAUSE_CRITICAL_GPIO;
    ++protectionGeneration;
  }
  if ((GPIO.in1.val & BIT(INPUT_PROTECTION_PIN - 32)) == 0) {
    protectionIsrReasons |= PROTECTION_CAUSE_EXTERNAL_GPIO;
    pendingProtectionIsrReasons |= PROTECTION_CAUSE_EXTERNAL_GPIO;
    ++protectionGeneration;
  }
  esp_err_t result = gpio_install_isr_service(ESP_INTR_FLAG_IRAM);
  if (result != ESP_OK) {
    criticalUnknown = true;
    protectionLatched = true;
    return false;
  }

  result = gpio_set_intr_type((gpio_num_t)INA_CRITICAL_PIN, GPIO_INTR_NEGEDGE);
  if (result == ESP_OK)
    result = gpio_set_intr_type((gpio_num_t)INPUT_PROTECTION_PIN, GPIO_INTR_NEGEDGE);
  if (result == ESP_OK)
    result = gpio_isr_handler_add((gpio_num_t)INA_CRITICAL_PIN, criticalProtectionISR, nullptr);
  if (result == ESP_OK)
    result = gpio_isr_handler_add((gpio_num_t)INPUT_PROTECTION_PIN, externalProtectionISR, nullptr);
  if (result != ESP_OK) {
    gpio_isr_handler_remove((gpio_num_t)INA_CRITICAL_PIN);
    gpio_isr_handler_remove((gpio_num_t)INPUT_PROTECTION_PIN);
    gpio_intr_disable((gpio_num_t)INA_CRITICAL_PIN);
    gpio_intr_disable((gpio_num_t)INPUT_PROTECTION_PIN);
    criticalUnknown = true;
    protectionLatched = true;
    return false;
  }

  portENTER_CRITICAL(&protectionMux);
  if ((GPIO.in & BIT(INA_CRITICAL_PIN)) == 0) {
    protectionIsrReasons |= PROTECTION_CAUSE_CRITICAL_GPIO;
    pendingProtectionIsrReasons |= PROTECTION_CAUSE_CRITICAL_GPIO;
    ++protectionGeneration;
    protectionLatched = true;
  }
  if ((GPIO.in1.val & BIT(INPUT_PROTECTION_PIN - 32)) == 0) {
    protectionIsrReasons |= PROTECTION_CAUSE_EXTERNAL_GPIO;
    pendingProtectionIsrReasons |= PROTECTION_CAUSE_EXTERNAL_GPIO;
    ++protectionGeneration;
    protectionLatched = true;
  }
  if (protectionIsrReasons != 0) {
    GPIO.out_w1ts = BIT(RELAY_PTT_AVAILABLE_PIN);
    GPIO.out1_w1ts.val = BIT(RELAY_3000V_TO_TUBE_PIN - 32);
  } else {
    protectionLatched = false;
  }
  protectionInterruptsReady = true;
  portEXIT_CRITICAL(&protectionMux);
  return true;
}

static_assert(RELAY_ACTIVE_LEVEL == LOW && RELAY_PTT_AVAILABLE_PIN == 15 &&
              RELAY_3000V_TO_TUBE_PIN == 42, "Protection GPIO polarity or pins changed");

bool setRelay(int pin, bool on) {
  if (pin == RELAY_PTT_AVAILABLE_PIN) {
    portENTER_CRITICAL(&protectionMux);
    const bool protectionActive = !protectionInterruptsReady || protectionLatched || protectionIsrReasons != 0 ||
      (GPIO.status & BIT(INA_CRITICAL_PIN)) != 0 ||
      (GPIO.status1.val & BIT(INPUT_PROTECTION_PIN - 32)) != 0 ||
      (GPIO.in & BIT(INA_CRITICAL_PIN)) == 0 ||
      (GPIO.in1.val & BIT(INPUT_PROTECTION_PIN - 32)) == 0;
    const bool requestActive = pttMonitorReady &&
      (GPIO.in & BIT(PTT_MONITOR_PIN)) == 0 &&
      (GPIO.status & BIT(PTT_MONITOR_PIN)) == 0;
    // No PTT command may be issued without a verified durable TX marker.
    const bool historyReady = powerHistoryStorageOk && powerHistoryValid &&
      (powerHistoryFlags & (POWER_HISTORY_ON | POWER_HISTORY_COOLING)) ==
        (POWER_HISTORY_ON | POWER_HISTORY_COOLING);
    const bool calibrationRequest = screenCalibrationTx && !screenCalibrationTimedOut &&
      !screenCalibrationInputInterrupted &&
      (GPIO.in & BIT(PTT_MONITOR_PIN)) != 0 &&
      (GPIO.status & BIT(PTT_MONITOR_PIN)) == 0 &&
      static_cast<uint64_t>(esp_timer_get_time()) < screenCalibrationDeadlineUs;
    const bool enabled = on && !protectionActive && (screenCalibrationTx ? calibrationRequest : requestActive) && historyReady;
    if (enabled) {
      GPIO.out_w1tc = BIT(RELAY_PTT_AVAILABLE_PIN);
      if (!pttCommandActive) {
        pttCommandActive = true;
        pttCommandStarted = true;
      }
    } else {
      releasePttCommand();
    }
    portEXIT_CRITICAL(&protectionMux);
    return enabled;
  }
  if (on && pin == RELAY_3000V_TO_TUBE_PIN) {
    portENTER_CRITICAL(&protectionMux);
    const bool protectionActive = !powerHistoryStorageOk || !protectionInterruptsReady || protectionLatched || protectionIsrReasons != 0 ||
      (GPIO.status & BIT(INA_CRITICAL_PIN)) != 0 ||
      (GPIO.status1.val & BIT(INPUT_PROTECTION_PIN - 32)) != 0 ||
      (GPIO.in & BIT(INA_CRITICAL_PIN)) == 0 ||
      (GPIO.in1.val & BIT(INPUT_PROTECTION_PIN - 32)) == 0;
    if (protectionActive) GPIO.out1_w1ts.val = BIT(RELAY_3000V_TO_TUBE_PIN - 32);
    else GPIO.out1_w1tc.val = BIT(RELAY_3000V_TO_TUBE_PIN - 32);
    portEXIT_CRITICAL(&protectionMux);
    return !protectionActive;
  }
  digitalWrite(pin, on ? RELAY_ACTIVE_LEVEL : !RELAY_ACTIVE_LEVEL);
  return on;
}

void updateInput(Input &in) {
  bool value = digitalRead(in.pin) == INPUT_ACTIVE_LEVEL;
  if (value != in.raw) {
    in.raw = value;
    in.since = millis();
  } else if (value != in.active && millis() - in.since >= in.debounceMs) {
    in.active = value;
    appLogPrintf("input GPIO %d -> %s\n", in.pin, value ? "active" : "inactive");
  }
}

AutoSelection automaticSelection() {
  const TciStatus tci = tciReadStatus();
  return selectAutomaticPoint(points, pointsCount, tci.link == TciLink::Connected, tci.radio);
}

const char *automaticBlockReason() {
  if (controlMode != ControlMode::Automatic)
    return nullptr;
  if (pendingRadioRequest != 0)
    return "ожидание подтверждения частоты трансивером";
  if (radioFrequencyFailed)
    return "трансивер не подтвердил частоту ячейки";
  const AutoSelection selection = automaticSelection();
  if (selection.block != AutoBlock::None)
    return autoBlockText(selection.block);
  if (autoSwitchRecoveryPending)
    return "восстановление положения БМЗ";
  if (autoAppliedFreqKhz != points[selection.index].freqKhz || currentFreqKhz != autoAppliedFreqKhz)
    return transceiverTransmitting() ? "ожидание отпускания PTT трансивера" : "ожидание перестройки по частоте трансивера";
  return nullptr;
}

// Почему PTT сейчас запрещён; nullptr - разрешён
const char *pttBlockReason() {
  if (screenCalibrationStorageFault || measurements.calibrationTransactionPending())
    return "не подтверждены настройки защиты сетки";
  if (screenCalibrationTx)
    return "идёт калибровка тока сетки";
  if (ampState == AMP_OFF)
    return "усилитель выключен";
  if (ampState == AMP_SOFTSTART)
    return "идёт плавный пуск";
  if (ampState == AMP_COOLING)
    return "идёт охлаждение";
  if (ampState != AMP_READY)
    return "идёт прогрев";
  if (protectionLatched || protectionIsrReasons != 0)
    return "сработала защита";
  if (!pttMonitorReady)
    return "неисправен контроль запроса PTT";
  if (!powerHistoryStorageOk)
    return "ошибка хранения состояния питания";
  if (!relayHv)
    return "анодное напряжение отключено";
  if (!measurementCalibration.idleValid)
    return "не откалиброван ток покоя второй сетки";
  if (!measurements.anodeLimitReady() || !measurements.screenLimitReady())
    return "не подтверждены пороги защиты INA3221";
  const char *automatic = automaticBlockReason();
  if (automatic)
    return automatic;
  if (servoCapPos < 0)
    return "нет связи с приводом КПЕ";
  if (servoVarioPos < 0)
    return "нет связи с приводом вариометра";
  if (capRetune.failed)
    return "КПЕ не встал в положение";
  if (varioRetune.failed)
    return "вариометр не встал в положение";
  if (lfSwitching)
    return "переключение подстёжки НЧ";
  if (servoSwitchPos < 0)
    return "нет связи с приводом переключателя БМЗ";
  if (switchHomeFailed)
    return "поиск геркона БМЗ завершился ошибкой";
  if (switchHomePending || switchHomeSearching || switchHomeChecking)
    return "поиск геркона в угле серво 0°";
  if (switchMoving)
    return "движение переключателя БМЗ";
  if (switchQueueCount > 0)
    return "ожидание команды переключателя БМЗ";
  if (!switchHomeKnown)
    return "положение БМЗ не подтверждено";
  if (switchFailed)
    return "переключатель БМЗ не отвечает или не встал в положение";
  return nullptr;
}

// Relay 6 closes the amplifier PTT only while the request and all permits
// are present. The protected GPIO write rechecks the request and protection.
void updatePtt() {
  if (screenCalibrationTx) {
    if (ampState != AMP_READY || protectionLatched || protectionIsrReasons != 0 || lfSwitching ||
        !relayHv || !measurements.anodeLimitReady()) {
      portENTER_CRITICAL(&protectionMux);
      screenCalibrationTx = false;
      releasePttCommand();
      portEXIT_CRITICAL(&protectionMux);
    }
    updatePttCooling();
    return;
  }
  bool allowed = pttBlockReason() == nullptr;
  if (allowed && (GPIO.in & BIT(PTT_MONITOR_PIN)) == 0 &&
      (powerHistoryFlags & POWER_HISTORY_COOLING) == 0) {
    if (!storePowerHistory(POWER_HISTORY_ON | POWER_HISTORY_COOLING))
      allowed = false;
    // Flash access can take time; re-evaluate all interlocks afterwards.
    if (pttBlockReason() != nullptr)
      allowed = false;
  }
  const bool previous = relayPttAvailable;
  relayPttAvailable = setRelay(RELAY_PTT_AVAILABLE_PIN, allowed);
  updatePttCooling();
  if (previous != relayPttAvailable) {
    if (!relayPttAvailable)
      pttOffSince = millis();
    appLogPrintf("PTT relay %s", relayPttAvailable ? "on" : "off");
  }
}

// CRITICAL читается раньше опроса датчиков: сначала снимаем разрешения,
// только потом читаем флаги, которые INA3221 сбрасывает при чтении.
void updateCriticalProtection() {
  portENTER_CRITICAL(&protectionMux);
  const uint8_t isrReasons = protectionIsrReasons;
  const uint8_t newIsrReasons = pendingProtectionIsrReasons;
  pendingProtectionIsrReasons = 0;
  portEXIT_CRITICAL(&protectionMux);
  const bool active = digitalRead(INA_CRITICAL_PIN) == LOW ||
                      digitalRead(INPUT_PROTECTION_PIN) == LOW || isrReasons != 0;
  uint16_t causes = measurements.takeCriticalFlags();
  if (!active && causes == 0) return;
  protectionLatched = true;
  updatePtt();
  relayHv = false;
  setRelay(RELAY_3000V_TO_TUBE_PIN, false);
  if (isrReasons & PROTECTION_CAUSE_CRITICAL_GPIO)
    causes |= PROTECTION_CAUSE_GPIO16;
  if (isrReasons & PROTECTION_CAUSE_EXTERNAL_GPIO)
    causes |= PROTECTION_CAUSE_GPIO43;
  if (newIsrReasons & PROTECTION_CAUSE_CRITICAL_GPIO) {
    if (!measurements.configured() || !measurements.readCriticalFlags())
      criticalUnknown = true;
    causes |= measurements.takeCriticalFlags();
  }
  criticalCauses |= causes;
  if (active && causes == 0) criticalUnknown = true;
}

// Начинает перестройку привода КПЕ или вариометра. Движение этих приводов не блокирует PTT.
// Цель отправляется всегда, даже прежняя: привод мог потерять питание и удержание.
void startRetune(Retune &r, int target) {
  r.moving = true;
  r.failed = false;
  r.target = target;
  updatePtt();
  setServoPosition(r.id, target);
  retuneStart = millis();
  lastRetuneCheck = 0;
}

// Перестройка КПЕ и вариометра в положения новой частоты
void retuneServos(int cap, int vario) {
  currentCap = constrain(cap, 0, TUNE_POS_MAX);
  currentVario = constrain(vario, 0, TUNE_POS_MAX);
  startRetune(capRetune, currentCap);
  startRetune(varioRetune, currentVario);
}

// Подстёжка НЧ: реле переключается с кратким снятием разрешения PTT,
// чтобы конденсаторы не коммутировались под несущей
void setLfBoost(bool on) {
  if (on == lfBoost)
    return;
  lfSwitching = true;
  updatePtt();
  delay(PTT_RELEASE_MS);
  lfBoost = on;
  setRelay(RELAY_LF_BOOST_PIN, on);
  lfSwitching = false;
  updatePtt();
  appLogPrintf("LF boost %s", on ? "on" : "off");
}

bool transceiverTransmitting() {
  const TciStatus tci = tciReadStatus();
  return tci.link == TciLink::Connected && tci.radio.transmitting;
}

void cancelRadioFrequency() {
  tciCancelFrequency();
  pendingRadioRequest = 0;
  pendingRadioFreqKhz = 0;
  radioFrequencyFailed = false;
}

void updateRadioFrequency() {
  if (pendingRadioRequest == 0)
    return;
  const TciStatus tci = tciReadStatus();
  if (tci.connection == pendingRadioConnection && tci.generation == pendingRadioGeneration &&
      tci.frequencyRequest == pendingRadioRequest && tci.frequencyState == TciFrequencyState::Confirmed &&
      tci.radio.frequencyValid && tci.radio.frequencyHz == static_cast<uint32_t>(pendingRadioFreqKhz) * 1000) {
    pendingRadioRequest = 0;
    pendingRadioFreqKhz = 0;
    autoAppliedFreqKhz = 0;
    return;
  }
  if (tci.link != TciLink::Connected || tci.connection != pendingRadioConnection ||
      tci.generation != pendingRadioGeneration || !tci.radio.runningKnown || !tci.radio.running ||
      millis() - pendingRadioSince > 5000 || (tci.frequencyRequest == pendingRadioRequest &&
      (tci.frequencyState == TciFrequencyState::Failed || tci.frequencyState == TciFrequencyState::Cancelled))) {
    tciCancelFrequency();
    pendingRadioRequest = 0;
    radioFrequencyFailed = true;
    appLogPrintf("TCI: cell %d kHz frequency request failed", pendingRadioFreqKhz);
    pendingRadioFreqKhz = 0;
  }
}

void updateAutomaticControl() {
  updateRadioFrequency();
  if (controlMode != ControlMode::Automatic)
    return;
  if (pendingRadioRequest != 0 || radioFrequencyFailed)
    return;
  if (autoSwitchRecoveryPending)
    return;
  if (ampState != AMP_READY) {
    autoAppliedFreqKhz = 0;
    return;
  }
  const AutoSelection selection = automaticSelection();
  if (selection.index < 0 || (selection.block != AutoBlock::None && !tuningMode)) {
    autoAppliedFreqKhz = 0;
    return;
  }
  const Point &point = points[selection.index];
  if (autoAppliedFreqKhz == point.freqKhz)
    return;
  updatePtt();
  if (transceiverTransmitting() || millis() - pttOffSince < PTT_RELEASE_MS)
    return;
  currentFreqKhz = point.freqKhz;
  retuneServos(point.cap, point.vario);
  setSwitch(point.sw);
  setLfBoost(point.lf == 1);
  autoAppliedFreqKhz = point.freqKhz;
  appLogPrintf("auto: cell %d kHz -> cap %d, vario %d, switch %d, lf %d", point.freqKhz, point.cap, point.vario, point.sw, point.lf);
}

bool automaticEditingAllowed() {
  const AutoSelection selection = automaticSelection();
  return pendingRadioRequest == 0 && !radioFrequencyFailed && selection.index >= 0 &&
         currentFreqKhz == points[selection.index].freqKhz && autoAppliedFreqKhz == currentFreqKhz &&
         !capRetune.moving && !varioRetune.moving;
}

bool switchCalibrationAllowedInAuto() {
  const AutoSelection selection = automaticSelection();
  return tuningMode && pendingRadioRequest == 0 && !radioFrequencyFailed &&
         selection.index >= 0 && currentFreqKhz == points[selection.index].freqKhz &&
         autoAppliedFreqKhz == currentFreqKhz && !capRetune.moving && !varioRetune.moving &&
         !transceiverTransmitting();
}

// Ручное движение в режиме настройки: перестройку по частоте больше не отслеживаем
void cancelRetune() {
  capRetune.moving = false;
  capRetune.failed = false;
  varioRetune.moving = false;
  varioRetune.failed = false;
  updatePtt();
}

void checkRetune(Retune &r) {
  if (!r.moving)
    return;
  int current = stsReadPosition(r.id);
  if (current >= 0 && abs(current - r.target) <= SERVO_TOLERANCE) {
    r.moving = false;
    appLogPrintf("%s servo: reached %d\n", r.name, current);
  } else if (millis() - retuneStart > SERVO_MOVE_TIMEOUT_MS) {
    r.moving = false;
    r.failed = true;
    appLogPrintf("%s servo: timeout\n", r.name);
  }
}

void updateRetune() {
  if (!capRetune.moving && !varioRetune.moving)
    return;
  if (millis() - lastRetuneCheck < SERVO_CHECK_MS)
    return;
  lastRetuneCheck = millis();
  checkRetune(capRetune);
  checkRetune(varioRetune);
  updatePtt();
}

// Сколько секунд осталось до конца охлаждения при выключении; 0 - питание можно снимать
int coolingSeconds() {
  if (ampState != AMP_COOLING)
    return 0;
  updatePttCooling();
  return (pttCooling.remainingMs(millis()) + 999) / 1000;
}

void startAmpPowerSequence();

#include "SwitchControl.inc"

void setAmpState(AmpState next) {
  ampState = next;
  ampStateSince = millis();
}

void beginStorageFaultCooling() {
  setAmpState(AMP_COOLING);
  setRelay(RELAY_PTT_AVAILABLE_PIN, false);
  setRelay(RELAY_3000V_TO_TUBE_PIN, false);
  setRelay(RELAY_220V_TO_ANOD_PIN, false);
  relayPttAvailable = false;
  relayHv = false;
  relayAnodePsu = false;
  pttCooling.markUnknown();
  setRelay(RELAY_POWER_PIN, true);
  relayPower = true;
  appLogPrintf("amp: storage unavailable; cooling without PTT or HV");
}

void startAmpPowerSequence() {
  if (ampState != AMP_OFF)
    return;
  const bool noPriorTx = powerHistoryStorageOk && powerHistoryValid && powerHistoryFlags == 0;
  if (!storePowerHistory(POWER_HISTORY_ON)) {
    appLogPrintf("amp: cannot persist power state; start inhibited");
    beginStorageFaultCooling();
    return;
  }
  relayPower = true;
  setRelay(RELAY_POWER_PIN, true);
  if (noPriorTx) {
    // A clean durable OFF record follows completed cooling. PTT cannot turn
    // on before this task starts the new power sequence.
    pttCooling = PttCooling();
    pttCooling.setNoTxHistory();
  }
  setAmpState(AMP_SOFTSTART);
  appLogPrintf("amp: power on, soft start after switch position 1 confirmed");
}

void ampPowerOn() {
  if (ampState != AMP_OFF || ampStartPending)
    return;
  if (!powerHistoryStorageOk) {
    beginStorageFaultCooling();
    return;
  }
  ampStartPending = true;
  appLogPrintf("amp: power-on requested; confirming switch position 1 first");
  requestSwitchHome();
  updatePtt();
}

void ampPowerOff() {
  if (ampState == AMP_COOLING)
    return;
  if (ampState == AMP_OFF) {
    if (ampStartPending) {
      ampStartPending = false;
      appLogPrintf("amp: pending power-on cancelled");
      updatePtt();
    }
    return;
  }
  ampStartPending = false;
  // PTT and high voltage are removed immediately; normal off cools while the switch returns home.
  setAmpState(AMP_COOLING);
  if (!pttMonitorReady)
    pttCooling.markUnknown();
  updatePtt();
  relayHv = false;
  setRelay(RELAY_3000V_TO_TUBE_PIN, false);
  relayAnodePsu = false;
  setRelay(RELAY_220V_TO_ANOD_PIN, false);
  lfBoost = false;
  setRelay(RELAY_LF_BOOST_PIN, false);
  cancelSwitchQueue("выключение усилителя имеет приоритет");
  switchHomePending = false;
  switchShutdownReturnPending = true;
  appLogPrintf("amp: cooling, returning switch to position 1 by tracked steps");
}

// Последовательность включения, защита и разрешение PTT
void updateAmp() {
  updateInput(protectionInput);
  if (!powerHistoryStorageOk && ampState != AMP_OFF && ampState != AMP_COOLING)
    ampPowerOff();
  uint32_t elapsed = millis() - ampStateSince;
  if (ampState == AMP_SOFTSTART && elapsed >= SOFTSTART_MS) {
    relaySoftstart = true;
    setRelay(RELAY_SOFTSTART_PIN, true);
    relayAnodePsu = true;
    setRelay(RELAY_220V_TO_ANOD_PIN, true);
    setAmpState(AMP_WARMUP);
    appLogPrintf("amp: soft start done, anode PSU on, warming up");
  } else if (ampState == AMP_WARMUP && elapsed >= WARMUP_MS) {
    updateCriticalProtection();
    if (protectionInput.active || digitalRead(INPUT_PROTECTION_PIN) == INPUT_ACTIVE_LEVEL) {
      if (!protectionLatched)
        appLogPrintf("amp: protection tripped, high voltage off");
      protectionLatched = true;
    }
    if (!protectionLatched) {
      relayHv = setRelay(RELAY_3000V_TO_TUBE_PIN, true);
    }
    const Point *p = findPoint(currentFreqKhz);
    lfBoost = p && p->lf == 1;
    setRelay(RELAY_LF_BOOST_PIN, lfBoost);
    setAmpState(AMP_READY);
    appLogPrintf("amp: warm-up done, anode %s", relayHv ? "on" : "blocked by protection");
  } else if (ampState == AMP_COOLING && coolingSeconds() == 0) {
    // AMP_COOLING inhibits relay 6; verify the command under the same lock.
    portENTER_CRITICAL(&protectionMux);
    const bool mayPowerOff = !pttCommandActive;
    if (mayPowerOff)
      GPIO.out1_w1ts.val = BIT(RELAY_SOFTSTART_PIN - 32) | BIT(RELAY_POWER_PIN - 32);
    portEXIT_CRITICAL(&protectionMux);
    if (mayPowerOff) {
      relaySoftstart = false;
      relayPower = false;
      const bool cleared = storePowerHistory(0);
      setAmpState(AMP_OFF);
      if (cleared)
        appLogPrintf("amp: cooling done, power off");
      else
        appLogPrintf("amp: cooling done; storage unavailable, PTT and HV inhibited");
    }
  }
  updatePtt();
}

// Управление (выбор частоты, ручная перестройка) доступно только в готовом состоянии
bool controlsLocked() {
  return ampState != AMP_READY;
}

// Калибровка переключателя («Привести в ноль» и прокрутка) доступна при выключенном и
// готовом усилителе; во время включения/прогрева/охлаждения заблокирована.
bool switchCalibLocked() {
  return ampState != AMP_OFF && ampState != AMP_READY;
}

const char *ampStateName() {
  switch (ampState) {
    case AMP_SOFTSTART: return "softstart";
    case AMP_WARMUP: return "warmup";
    case AMP_READY: return "ready";
    case AMP_COOLING: return "cooling";
    default: return "off";
  }
}

// Сколько секунд осталось до конца текущего этапа включения
int ampRemainSeconds() {
  uint32_t duration = 0;
  if (ampState == AMP_SOFTSTART)
    duration = SOFTSTART_MS;
  else if (ampState == AMP_WARMUP)
    duration = WARMUP_MS;
  else if (ampState == AMP_COOLING)
    return coolingSeconds();
  uint32_t elapsed = millis() - ampStateSince;
  return duration > elapsed ? (duration - elapsed + 999) / 1000 : 0;
}

void pollServos() {
  if (millis() - lastServoPoll < SERVO_POLL_MS)
    return;
  lastServoPoll = millis();
  int capBefore = servoCapPos;
  int varioBefore = servoVarioPos;
  int switchBefore = servoSwitchPos;
  servoCapPos = stsReadPosition(SERVO_ID_CAP);
  servoVarioPos = stsReadPosition(SERVO_ID_VARIO);
  servoSwitchPos = readSwitchPos();

  // Привод снова на связи (например, вернулось питание 12 В): удержание у него выключено,
  // вал мог сдвинуться - ставим его в положение текущей частоты, PTT снят до окончания
  if (controlMode == ControlMode::Automatic &&
      ((capBefore < 0 && servoCapPos >= 0) || (varioBefore < 0 && servoVarioPos >= 0) ||
       (switchBefore < 0 && servoSwitchPos >= 0)))
    autoAppliedFreqKhz = 0;
  bool restore = controlMode == ControlMode::Manual && ampState != AMP_OFF && findPoint(currentFreqKhz) != nullptr;
  if (restore && capBefore < 0 && servoCapPos >= 0 && currentCap >= 0) {
    appLogPrintf("cap servo: link restored");
    startRetune(capRetune, currentCap);
  }
  if (restore && varioBefore < 0 && servoVarioPos >= 0 && currentVario >= 0) {
    appLogPrintf("vario servo: link restored");
    startRetune(varioRetune, currentVario);
  }
  if (switchBefore >= 0 && servoSwitchPos < 0) {
    handleSwitchLinkLost();
  } else if (switchBefore < 0 && servoSwitchPos >= 0) {
    switchLinkKnown = true;
    switchFailed = false;
    switchErrorText = "";
    appLogPrintf("switch: servo ID 3 communication restored, angle=%d", servoSwitchPos);
    autoSwitchRecoveryPending = controlMode == ControlMode::Automatic;
    requestSwitchHome();
  }
  updatePtt();  // связь с приводами влияет на разрешение PTT
}

const char *jsonBool(bool value) {
  return value ? "true" : "false";
}

// Значение старше секунды не считаем актуальным.
String measurementNumber(const MeasurementValue &value, uint32_t now, float offset) {
  return value.valid && now - value.sampledAt <= 1000 ? String(value.value + offset, 3) : String("null");
}

void sendError(int code, const char *message);
void sendState();

bool validMeasurementCalibration(const MeasurementCalibration &c) {
  if (!isfinite(c.anodeOffset) || !isfinite(c.screenOffset) || !isfinite(c.gridOffset) ||
      !isfinite(c.powerOffset) || !isfinite(c.screenIdle) || c.idleValid > 1 ||
      fabsf(c.screenOffset) > 1000 || fabsf(c.gridOffset) > 1000 ||
      fabsf(c.powerOffset) > 100000 || c.screenIdle < 0) return false;
  const float anodeSteps = (900.0f - c.anodeOffset) * measurementConfig.anodeShuntOhms / 0.04f;
  const float screenSteps = (70.0f + c.screenIdle - c.screenOffset) * measurementConfig.screenShuntOhms / 0.04f;
  return anodeSteps >= 0 && anodeSteps < 4095 &&
      (!c.idleValid || (screenSteps > 0 && screenSteps < 4095));
}

bool setScreenCalibrationPending(bool pending) {
  const uint32_t value = pending ? 1u : 0u;
  if (checkedPreferencesSave(prefs, "screen_pending", value) == CheckedSaveResult::Ok) return true;
  screenCalibrationStorageFault = true;
  return false;
}

void loadMeasurementCalibration() {
  uint32_t pending = 0;
  const size_t pendingLength = prefs.getBytesLength("screen_pending");
  const bool pendingRead = pendingLength == sizeof(pending) &&
      prefs.getBytes("screen_pending", &pending, sizeof(pending)) == sizeof(pending);
  if (pendingLength != 0 && (!pendingRead || pending != 0))
    screenCalibrationStorageFault = true;
  MeasurementCalibration stored = {};
  const size_t storedLength = prefs.getBytesLength("measurecal");
  const bool storedValid = storedLength == sizeof(stored) &&
      prefs.getBytes("measurecal", &stored, sizeof(stored)) == sizeof(stored) &&
      validMeasurementCalibration(stored);
  if (storedValid) {
    measurementCalibration = stored;
    if (screenCalibrationStorageFault && stored.idleValid) {
      screenCalibrationRecovery = stored;
      screenCalibrationRecoveryAvailable = true;
    }
  }
  if (screenCalibrationStorageFault && pendingRead && pending == 1 &&
      !measurementCalibration.idleValid &&
      (storedLength == 0 || storedValid))
    screenCalibrationRetryAvailable = true;
  if (screenCalibrationStorageFault) measurementCalibration.idleValid = 0;
  measurements.setCalibration(measurementCalibration.anodeOffset, measurementCalibration.screenOffset,
                              measurementCalibration.idleValid, measurementCalibration.screenIdle);
}

bool readCalibrationArgument(const char *name, float &value) {
  if (!server.hasArg(name)) return false;
  const String text = server.arg(name);
  if (text.length() == 0) return false;
  char *end = nullptr;
  value = strtof(text.c_str(), &end);
  return end != text.c_str() && *end == 0 && isfinite(value);
}

void handleMeasurementCalibration() {
  if (screenCalibrationTx || measurements.calibrationTransactionPending() || pttCommandActive ||
      screenCalibrationStorageFault) {
    sendError(409, "Передача или калибровка активна, либо состояние памяти не подтверждено");
    return;
  }
  MeasurementCalibration next = {};
  if (!readCalibrationArgument("anode", next.anodeOffset) ||
      !readCalibrationArgument("screen", next.screenOffset) ||
      !readCalibrationArgument("grid", next.gridOffset) ||
      !readCalibrationArgument("power", next.powerOffset)) {
    sendError(400, "Введите численные корректировки всех каналов");
    return;
  }
  const String idle = server.arg("idle");
  if (idle.length()) {
    if (!readCalibrationArgument("idle", next.screenIdle)) {
      sendError(400, "Некорректный холостой ток");
      return;
    }
    next.idleValid = 1;
  }
  if (!validMeasurementCalibration(next)) {
    sendError(400, "Значение вне диапазона измерения или порога защиты");
    return;
  }
  if (protectionLatched || digitalRead(INA_CRITICAL_PIN) == LOW) {
    sendError(409, "Сначала устраните причину и сбросьте защиту");
    return;
  }
  if (checkedPreferencesSave(prefs, "measurecal", next) != CheckedSaveResult::Ok) {
    screenCalibrationStorageFault = true;
    sendError(500, "Не удалось проверить сохранение настроек");
    return;
  }
  measurementCalibration = next;
  measurements.setCalibration(next.anodeOffset, next.screenOffset, next.idleValid, next.screenIdle);
  sendState();
}

bool screenCalibrationProtectionClear(uint32_t generation) {
  portENTER_CRITICAL(&protectionMux);
  const bool clear = generation == protectionGeneration && !protectionLatched &&
      protectionIsrReasons == 0 && pendingProtectionIsrReasons == 0 &&
      (GPIO.status & BIT(INA_CRITICAL_PIN)) == 0 &&
      (GPIO.status1.val & BIT(INPUT_PROTECTION_PIN - 32)) == 0 &&
      (GPIO.in & BIT(INA_CRITICAL_PIN)) != 0 &&
      (GPIO.in1.val & BIT(INPUT_PROTECTION_PIN - 32)) != 0;
  portEXIT_CRITICAL(&protectionMux);
  return clear;
}

bool screenCalibrationRunning() {
  const ScreenCalibration::State state = screenCalibration.state();
  return state == ScreenCalibration::State::Settling ||
      state == ScreenCalibration::State::Sampling || state == ScreenCalibration::State::Release;
}

void releaseScreenCalibrationPtt() {
  portENTER_CRITICAL(&protectionMux);
  screenCalibrationTx = false;
  releasePttCommand();
  portEXIT_CRITICAL(&protectionMux);
  relayPttAvailable = false;
  updatePttCooling();
}

void finishScreenCalibration() {
  releaseScreenCalibrationPtt();
  relayHv = setRelay(RELAY_3000V_TO_TUBE_PIN, false);
  screenCalibration.confirmReleased();
  float idle = 0;
  MeasurementCalibration next = measurementCalibration;
  const uint32_t generation = screenCalibrationGeneration;
  bool saved = false;
  if (screenCalibration.result(idle)) {
    next.screenIdle = idle;
    next.idleValid = 1;
    if (validMeasurementCalibration(next) && !protectionLatched && protectionIsrReasons == 0 &&
        screenCalibrationProtectionClear(generation) && measurements.setWorkingScreenLimit(idle) == nullptr &&
        screenCalibrationProtectionClear(generation) &&
        checkedPreferencesSave(prefs, "measurecal", next) == CheckedSaveResult::Ok) {
      saved = measurements.commitScreenCalibration(idle);
      if (saved) measurementCalibration = next;
      else {
        screenCalibrationStorageFault = true;
        screenCalibrationRetryAvailable = false;
      }
    } else {
      screenCalibrationStorageFault = true;
      screenCalibrationRetryAvailable = false;
    }
  }
  if (saved && screenCalibrationRetryAvailable && screenCalibrationProtectionClear(generation))
    screenCalibrationStorageFault = false;
  if (saved && !screenCalibrationProtectionClear(generation))
    screenCalibrationStorageFault = true;
  if (!saved && measurements.calibrationTransactionPending() &&
      (!screenCalibrationStorageFault || screenCalibrationRetryAvailable)) {
    if (measurements.rollbackScreenCalibration() != nullptr) {
      screenCalibrationStorageFault = true;
      screenCalibrationRetryAvailable = false;
    }
  }
  if (!screenCalibrationStorageFault && !setScreenCalibrationPending(false))
    screenCalibrationStorageFault = true;
  if (saved && !screenCalibrationProtectionClear(generation)) {
    screenCalibrationStorageFault = true;
    setScreenCalibrationPending(true);
  }
  if (saved && !screenCalibrationStorageFault) screenCalibrationRetryAvailable = false;
  if (ampState == AMP_READY && !protectionLatched &&
      (!screenCalibrationStorageFault || screenCalibrationRetryAvailable))
    relayHv = setRelay(RELAY_3000V_TO_TUBE_PIN, true);
}

void updateScreenCalibration() {
  if (!screenCalibrationRunning()) return;
  if (!screenCalibrationTx || !pttCommandActive || ampState != AMP_READY || !relayHv ||
      protectionLatched || protectionIsrReasons != 0 || !measurements.anodeLimitReady() ||
      !measurements.anode().valid || !measurements.screenRaw().valid ||
      millis() - measurements.anode().sampledAt > 500 || millis() - measurements.screenRaw().sampledAt > 500 ||
      digitalRead(PTT_MONITOR_PIN) == LOW) {
    screenCalibration.protection();
  }
  screenCalibration.tick(millis());
  if (screenCalibration.state() == ScreenCalibration::State::Settling ||
      screenCalibration.state() == ScreenCalibration::State::Sampling) {
    uint16_t status = 0;
    if (measurements.readCalibrationStatus(status) != nullptr) {
      screenCalibration.sensorError();
    } else {
      updateCriticalProtection();
      if (protectionLatched || protectionIsrReasons != 0) screenCalibration.protection();
      screenCalibration.statusCleared();
      if ((status & 1u) != 0 && screenCalibration.conversionReady(millis())) {
        float raw = 0;
        if (measurements.readCalibrationScreen(raw) != nullptr)
          screenCalibration.sensorError();
        else
          screenCalibration.sample(millis(), raw);
      }
    }
  }
  if (screenCalibration.state() == ScreenCalibration::State::Release)
    finishScreenCalibration();
}

void recoverScreenCalibration() {
  if (server.arg("confirm") != "1" || !screenCalibrationRecoveryAvailable || ampState != AMP_OFF ||
      pttCommandActive || digitalRead(PTT_MONITOR_PIN) == LOW || protectionLatched ||
      protectionIsrReasons != 0 || !measurements.anodeLimitReady()) {
    sendError(409, "Выключите усилитель и подтвердите проверку сохранённого значения");
    return;
  }
  MeasurementCalibration stored = {};
  if (prefs.getBytesLength("measurecal") != sizeof(stored) ||
      prefs.getBytes("measurecal", &stored, sizeof(stored)) != sizeof(stored) ||
      memcmp(&stored, &screenCalibrationRecovery, sizeof(stored)) != 0 ||
      !validMeasurementCalibration(stored) || !stored.idleValid) {
    sendError(409, "Сохранённое значение не подтверждено");
    return;
  }
  const uint32_t generation = protectionGeneration;
  if (measurements.setWorkingScreenLimit(stored.screenIdle) != nullptr ||
      !screenCalibrationProtectionClear(generation) ||
      !measurements.commitScreenCalibration(stored.screenIdle) || !setScreenCalibrationPending(false)) {
    screenCalibrationStorageFault = true;
    sendError(500, "Не удалось проверить восстановление");
    return;
  }
  if (!screenCalibrationProtectionClear(generation)) {
    screenCalibrationStorageFault = true;
    setScreenCalibrationPending(true);
    sendError(409, "Защита сработала во время восстановления");
    return;
  }
  measurementCalibration = stored;
  screenCalibrationStorageFault = false;
  screenCalibrationRecoveryAvailable = false;
  sendState();
}

void handleScreenCalibration() {
  if (server.arg("action") == "recover") {
    recoverScreenCalibration();
    return;
  }
  if (server.arg("action") == "cancel") {
    screenCalibration.cancel();
    if (screenCalibrationRunning()) finishScreenCalibration();
    sendState();
    return;
  }
  if (server.arg("action") != "start" || server.arg("noRf") != "1") {
    sendError(400, "Подтвердите отсутствие входного ВЧ-сигнала");
    return;
  }
  portENTER_CRITICAL(&protectionMux);
  const uint64_t timerHeartbeat = screenCalibrationTimerHeartbeatUs;
  const bool timerAlive = timerHeartbeat != 0 &&
      static_cast<uint64_t>(esp_timer_get_time()) - timerHeartbeat < 100000;
  portEXIT_CRITICAL(&protectionMux);
  if (screenCalibrationRunning() || (screenCalibrationStorageFault && !screenCalibrationRetryAvailable) ||
      !screenCalibrationTimerReady || !timerAlive ||
      ampState != AMP_READY || !relayHv || protectionLatched || protectionIsrReasons != 0 ||
      !pttMonitorReady || digitalRead(PTT_MONITOR_PIN) == LOW || pttCommandActive ||
      !measurements.anodeLimitReady() || !measurements.anode().valid || !measurements.screenRaw().valid ||
      millis() - measurements.anode().sampledAt > 500 || millis() - measurements.screenRaw().sampledAt > 500) {
    sendError(409, "Нет условий для калибровки");
    return;
  }
  screenCalibrationGeneration = protectionGeneration;
  if (!setScreenCalibrationPending(true)) {
    sendError(500, "Не удалось сохранить признак калибровки");
    return;
  }
  relayHv = setRelay(RELAY_3000V_TO_TUBE_PIN, false);
  if (measurements.setTemporaryScreenLimit() != nullptr) {
    screenCalibrationStorageFault = true;
    sendError(500, "Не удалось проверить защитный порог");
    return;
  }
  if (!storePowerHistory(POWER_HISTORY_ON | POWER_HISTORY_COOLING) ||
      protectionLatched || protectionIsrReasons != 0 ||
      screenCalibrationGeneration != protectionGeneration || ampState != AMP_READY ||
      digitalRead(PTT_MONITOR_PIN) == LOW) {
    if (measurements.rollbackScreenCalibration() != nullptr ||
        (!screenCalibrationRetryAvailable && !setScreenCalibrationPending(false)))
      screenCalibrationStorageFault = true;
    if ((!screenCalibrationStorageFault || screenCalibrationRetryAvailable) && ampState == AMP_READY)
      relayHv = setRelay(RELAY_3000V_TO_TUBE_PIN, true);
    sendError(409, "Условия изменились во время подготовки");
    return;
  }
  relayHv = setRelay(RELAY_3000V_TO_TUBE_PIN, true);
  if (!relayHv) {
    if (measurements.rollbackScreenCalibration() != nullptr ||
        (!screenCalibrationRetryAvailable && !setScreenCalibrationPending(false)))
      screenCalibrationStorageFault = true;
    sendError(409, "Анодное напряжение заблокировано");
    return;
  }
  ScreenCalibration::Preconditions conditions = {true, true, true, true, true, true};
  portENTER_CRITICAL(&protectionMux);
  screenCalibrationTimedOut = false;
  screenCalibrationInputInterrupted = false;
  screenCalibrationDeadlineUs = static_cast<uint64_t>(esp_timer_get_time()) + 4500000ULL;
  screenCalibrationTx = true;
  portEXIT_CRITICAL(&protectionMux);
  relayPttAvailable = setRelay(RELAY_PTT_AVAILABLE_PIN, true);
  if (!relayPttAvailable || !screenCalibration.start(conditions, millis(), measurementCalibration.screenOffset)) {
    releaseScreenCalibrationPtt();
    relayHv = setRelay(RELAY_3000V_TO_TUBE_PIN, false);
    if (measurements.rollbackScreenCalibration() != nullptr ||
        (!screenCalibrationRetryAvailable && !setScreenCalibrationPending(false)))
      screenCalibrationStorageFault = true;
    if ((!screenCalibrationStorageFault || screenCalibrationRetryAvailable) && ampState == AMP_READY)
      relayHv = setRelay(RELAY_3000V_TO_TUBE_PIN, true);
    sendError(409, "Не удалось включить PTT");
    return;
  }
  updatePttCooling();
  sendState();
}

// Линейная калибровка проходит через ноль; коэффициент хранится отдельно от калибровки защиты.
void loadPowerScale() {
  float stored = NAN;
  if (prefs.getBytesLength("power_scale") == sizeof(stored) &&
      prefs.getBytes("power_scale", &stored, sizeof(stored)) == sizeof(stored) &&
      isfinite(stored) && stored > 0.0f)
    powerScale = stored;
  else
    powerScale = NAN;
}

void handlePowerCalibration() {
  if (screenCalibrationRunning() || screenCalibrationTx || measurements.calibrationTransactionPending() ||
      pttCommandActive) {
    sendError(409, "Передача или калибровка активна");
    return;
  }
  float referenceUa = 0.0f;
  float referenceW = 0.0f;
  if (!readCalibrationArgument("referenceUa", referenceUa) || referenceUa <= 0.0f ||
      !readCalibrationArgument("referenceW", referenceW) || referenceW <= 0.0f) {
    sendError(400, "Укажите положительные конечные значения мкА и Вт");
    return;
  }
  const float next = referenceW / referenceUa;
  if (!isfinite(next) || next <= 0.0f) {
    sendError(400, "Коэффициент вне допустимого диапазона");
    return;
  }
  if (checkedPreferencesSave(prefs, "power_scale", next) != CheckedSaveResult::Ok) {
    powerScale = NAN;
    sendError(500, "Не удалось проверить сохранение коэффициента мощности");
    return;
  }
  powerScale = next;
  sendState();
}

String powerNumber(float value) {
  if (!isfinite(value)) return String("null");
  char text[24];
  snprintf(text, sizeof(text), "%.9g", static_cast<double>(value));
  return String(text);
}

String powerWattsNumber(const MeasurementValue &value, uint32_t now) {
  if (!value.valid || now - value.sampledAt > 1000 || !isfinite(powerScale) || powerScale <= 0.0f)
    return "null";
  const float watts = (value.value + measurementCalibration.powerOffset) * powerScale;
  return powerNumber(watts);
}

void freezeProtectionPeaks() {
  if (!protectionLatched || protectionPeaks.frozen()) return;
  portENTER_CRITICAL(&protectionMux);
  const uint64_t tripUs = firstTripUs;
  portEXIT_CRITICAL(&protectionMux);
  // A polled alarm without an interrupt uses the time it was detected.
  protectionPeaks.freeze(tripUs ? tripUs : esp_timer_get_time(), powerScale);
}

void pollProtectionMeters() {
  const uint32_t now = millis();
  if (!measurements.update(now) || protectionPeaks.frozen()) return;
  // Stamp completion, not the start of a potentially blocking I2C transfer.
  const uint64_t atUs = esp_timer_get_time();
  const MeasurementValue a = measurements.anode();
  const MeasurementValue s = measurements.screenRaw();
  const MeasurementValue g = measurements.grid();
  const MeasurementValue p = measurements.powerMicroamps();
  if (a.valid && a.sampledAt == now)
    protectionPeaks.record(atUs, ProtectionPeaks::Anode, a.value + measurementCalibration.anodeOffset);
  if (s.valid && s.sampledAt == now && measurementCalibration.idleValid)
    protectionPeaks.record(atUs, ProtectionPeaks::Screen,
                           s.value + measurementCalibration.screenOffset - measurementCalibration.screenIdle);
  if (g.valid && g.sampledAt == now)
    protectionPeaks.record(atUs, ProtectionPeaks::Grid, g.value + measurementCalibration.gridOffset);
  if (p.valid && p.sampledAt == now)
    protectionPeaks.record(atUs, ProtectionPeaks::Power, p.value + measurementCalibration.powerOffset);
}

String protectionPeaksJson() {
  if (!protectionLatched) return "null";
  freezeProtectionPeaks();
  return String("{\"windowMs\":") + String(ProtectionPeaks::windowMs) +
      ",\"anodeMa\":" + powerNumber(protectionPeaks.value(ProtectionPeaks::Anode)) +
      ",\"screenMa\":" + powerNumber(protectionPeaks.value(ProtectionPeaks::Screen)) +
      ",\"gridMa\":" + powerNumber(protectionPeaks.value(ProtectionPeaks::Grid)) +
      ",\"powerUa\":" + powerNumber(protectionPeaks.value(ProtectionPeaks::Power)) +
      ",\"powerW\":" + powerNumber(protectionPeaks.watts()) + "}";
}

// pcap/pvario/psw - положения из таблицы для текущей частоты
void sendState() {
  const Point *p = findPoint(currentFreqKhz);
  String json = "{\"freq\":" + String(currentFreqKhz) + ",\"cap\":" + String(currentCap) +
                ",\"vario\":" + String(currentVario) + ",\"sw\":" + String(currentSwitch) +
                ",\"swmax\":" + String(SWITCH_POSITIONS) + ",\"swZero\":" + jsonBool(switchHomeKnown) +
                ",\"swQueue\":" + String(switchQueueCount) + ",\"swQueueBusy\":" + jsonBool(switchBusy()) +
                ",\"swError\":\"" + String(switchErrorText) + "\",\"tuning\":" + (tuningMode ? "true" : "false") +
                ",\"saved\":" + (p && p->saved ? "true" : "false") +
                ",\"pcap\":" + String(p ? p->cap : -1) + ",\"pvario\":" + String(p ? p->vario : -1) +
                ",\"psw\":" + String(p ? p->sw : 0) + ",\"plf\":" + String(p ? p->lf : 0);
  const char *reason = pttBlockReason();
  portENTER_CRITICAL(&protectionMux);
  const bool pttOutput = pttCommandActive;
  portEXIT_CRITICAL(&protectionMux);
  json += String(",\"amp\":\"") + ampStateName() + "\",\"remain\":" + String(ampRemainSeconds()) +
          ",\"power\":" + jsonBool(relayPower) + ",\"soft\":" + jsonBool(relaySoftstart) +
          ",\"ampStartPending\":" + jsonBool(ampStartPending) +
          ",\"anodePsu\":" + jsonBool(relayAnodePsu) + ",\"anode\":" + jsonBool(relayHv) +
          ",\"lf\":" + jsonBool(lfBoost) +
          ",\"protect\":" + jsonBool(protectionInput.active) + ",\"protectLatched\":" + jsonBool(protectionLatched) +
          ",\"pttAllowed\":" + jsonBool(reason == nullptr) +
          ",\"pttOutput\":" + jsonBool(pttOutput) +
          ",\"pttReason\":\"" + (reason ? reason : "") + "\"" +
          ",\"servoCap\":" + String(servoCapPos) + ",\"servoVario\":" + String(servoVarioPos) +
          ",\"servoSwitch\":" + String(servoSwitchPos) + ",\"swMoving\":" + jsonBool(switchMoving) +
          ",\"swFailed\":" + jsonBool(switchFailed) +
#if SWITCH_HOME_ENABLED
          ",\"swHome\":" + jsonBool(switchHomeActive) + ",\"swHomeSearch\":" + jsonBool(switchHomeSearching) +
          ",\"swHomeChecking\":" + jsonBool(switchHomeChecking) +
          ",\"swHomeSampleKnown\":" + jsonBool(switchHomeSampleKnown) +
          ",\"swHomeSteps\":" + String(switchHomeSearchedSteps) +
          ",\"swHomeFailed\":" + jsonBool(switchHomeFailed) +
#endif
          ",\"capMoving\":" + jsonBool(capRetune.moving) + ",\"capFailed\":" + jsonBool(capRetune.failed) +
          ",\"varioMoving\":" + jsonBool(varioRetune.moving) + ",\"varioFailed\":" + jsonBool(varioRetune.failed) +
          ",\"api\":" + String(WWW_API_VERSION) + ",\"logsEnabled\":" + jsonBool(appLogEnabled()) +
          ",\"control\":\"" + (controlMode == ControlMode::Automatic ? "auto" : "manual") + "\"";
  json += ",\"radioPending\":" + String(pendingRadioFreqKhz) + ",\"radioFailed\":" + jsonBool(radioFrequencyFailed);
  const AutoSelection selection = automaticSelection();
  const TciStatus selectionTci = tciReadStatus();
  const bool canSelect = ampState == AMP_READY && (controlMode == ControlMode::Manual ||
      (tuningMode && pendingRadioRequest == 0 && selectionTci.link == TciLink::Connected &&
       selectionTci.radio.runningKnown && selectionTci.radio.running && !transceiverTransmitting()));
  const bool canEdit = ampState == AMP_READY && tuningMode && currentFreqKhz > 0 &&
      (controlMode == ControlMode::Manual || automaticEditingAllowed());
  json += ",\"autoTarget\":" + String(selection.index >= 0 ? points[selection.index].freqKhz : 0) +
          ",\"canSelect\":" + jsonBool(canSelect) + ",\"canEdit\":" + jsonBool(canEdit);
  const TciStatus tci = tciReadStatus();
  const bool connected = tci.link == TciLink::Connected;
  const bool dataValid = connected && (!tci.radio.runningKnown || tci.radio.running);
  json += String(",\"tci\":{\"host\":\"") + tciSettings.host + "\",\"port\":" + String(tciSettings.port) +
          ",\"enabled\":" + jsonBool(tciSettings.enabled) + ",\"link\":\"" + tciLinkName(tci.link) +
          "\",\"running\":" + (connected && tci.radio.runningKnown ? jsonBool(tci.radio.running) : "null") +
          ",\"frequency\":" + (dataValid && tci.radio.frequencyValid ? String(tci.radio.frequencyHz) : String("null")) +
          ",\"modulation\":" + (dataValid && tci.radio.modulationValid ? String("\"") + tci.radio.modulation + "\"" : String("null")) + "}}";
  const uint32_t measurementNow = millis();
  json.remove(json.length() - 1);
  json += String(",\"measurements\":{\"calibrationState\":") + String(static_cast<int>(screenCalibration.state())) +
          ",\"calibrationError\":" + String(static_cast<int>(screenCalibration.error())) +
          ",\"calibrationFault\":" + jsonBool(screenCalibrationStorageFault) +
          ",\"calibrationRetry\":" + jsonBool(screenCalibrationRetryAvailable) +
          ",\"calibrationRecovery\":" + (screenCalibrationRecoveryAvailable ? String(screenCalibrationRecovery.screenIdle, 3) : String("null")) +
          ",\"configured\":" + jsonBool(measurements.configured()) +
          ",\"ina226\":\"" + measurements.ina226Status() + "\",\"ina3221\":\"" + measurements.ina3221Status() +
          "\",\"anodeMa\":" + measurementNumber(measurements.anode(), measurementNow, measurementCalibration.anodeOffset) +
          ",\"screenRawMa\":" + measurementNumber(measurements.screenRaw(), measurementNow, measurementCalibration.screenOffset) +
          ",\"gridMa\":" + measurementNumber(measurements.grid(), measurementNow, measurementCalibration.gridOffset) +
          ",\"powerUa\":" + measurementNumber(measurements.powerMicroamps(), measurementNow, measurementCalibration.powerOffset) +
          ",\"powerScale\":" + (isfinite(powerScale) && powerScale > 0.0f ? powerNumber(powerScale) : String("null")) +
          ",\"powerW\":" + powerWattsNumber(measurements.powerMicroamps(), measurementNow) +
          ",\"screenMa\":" + (measurementCalibration.idleValid ?
              measurementNumber(measurements.screenRaw(), measurementNow, measurementCalibration.screenOffset - measurementCalibration.screenIdle) : String("null")) +
          ",\"screenCalibrated\":" + jsonBool(measurementCalibration.idleValid) +
          ",\"anodeLimitSet\":" + jsonBool(measurements.anodeLimitReady()) +
          ",\"screenLimitSet\":" + jsonBool(measurements.screenLimitReady()) +
          ",\"criticalStatus\":\"" + measurements.criticalStatus() + "\"" +
          ",\"peaks\":" + protectionPeaksJson() +
          ",\"criticalCauses\":" + String(criticalCauses) +
          ",\"criticalUnknown\":" + jsonBool(criticalUnknown) +
          ",\"anodeOffset\":" + String(measurementCalibration.anodeOffset, 3) +
          ",\"screenOffset\":" + String(measurementCalibration.screenOffset, 3) +
          ",\"gridOffset\":" + String(measurementCalibration.gridOffset, 3) +
          ",\"powerOffset\":" + String(measurementCalibration.powerOffset, 3) +
          ",\"screenIdle\":" + (measurementCalibration.idleValid ? String(measurementCalibration.screenIdle, 3) : String("null")) + "}}";
  server.send(200, "application/json", json);
}

void sendError(int code, const char *message) {
  appLogPrintf("HTTP %d %s: %s", code, server.uri().c_str(), message);
  server.send(code, "application/json", String("{\"error\":\"") + message + "\"}");
}

void handleLogs() {
  static char snapshot[LogBuffer::TextCapacity];
  if (!appLogSnapshot(snapshot)) {
    sendError(503, "Журнал занят, повторите запрос");
    return;
  }
  server.sendHeader("Cache-Control", "no-store");
  if (server.uri() == "/api/logs/download")
    server.sendHeader("Content-Disposition", "attachment; filename=\"tubeamp-log.txt\"");
  server.setContentLength(strlen(snapshot));
  server.send(200, "text/plain; charset=utf-8", "");
  server.sendContent(snapshot, strlen(snapshot));
}

void handleLogging() {
  const String value = server.arg("enabled");
  if (value != "0" && value != "1") {
    sendError(400, "Укажите enabled=0 или enabled=1");
    return;
  }
  const bool enabled = value == "1";
  if (enabled != appLogEnabled()) {
    if (prefs.putBool("logging", enabled) == 0) {
      sendError(500, "Не удалось сохранить включение журнала");
      return;
    }
    if (enabled)
      appLogSetEnabled(true);
    appLogPrintf("logging: %s", enabled ? "enabled" : "disabled");
    appLogSetEnabled(enabled);
  }
  sendState();
}

void handleControlMode() {
  const String value = server.arg("mode");
  if (value != "manual" && value != "auto") {
    sendError(400, "Укажите mode=manual или mode=auto");
    return;
  }
  const ControlMode next = value == "auto" ? ControlMode::Automatic : ControlMode::Manual;
  if (next != controlMode) {
    if (prefs.putBool("auto", next == ControlMode::Automatic) == 0) {
      sendError(500, "Не удалось сохранить режим управления");
      return;
    }
    cancelRadioFrequency();
    controlMode = next;
    autoAppliedFreqKhz = 0;
    updatePtt();
    appLogPrintf("control: %s", value.c_str());
  }
  sendState();
}

void handleTciSettings() {
  if (!tuningMode) {
    sendError(409, "Включите режим настройки");
    return;
  }
  if (!tciAvailable) {
    sendError(503, "TCI-клиент не запущен: перезагрузите контроллер");
    return;
  }
  TciSettings settings;
  if (!parseTciSettings(server.arg("host"), server.arg("port"), server.arg("enabled"), settings)) {
    sendError(400, "Укажите IPv4-адрес компьютера и порт от 1 до 65535");
    return;
  }
  const String stored = String(settings.enabled ? "1;" : "0;") + settings.host + ";" + String(settings.port);
  if (prefs.getString("tci", "") != stored) {
    if (prefs.putString("tci", stored) == 0) {
      sendError(500, "Не удалось сохранить настройки TCI");
      return;
    }
    tciSettings = settings;
    cancelRadioFrequency();
    autoAppliedFreqKhz = 0;
    tciConfigure(tciSettings);
  }
  sendState();
}

const char *contentTypeFor(const String &name) {
  if (name.endsWith(".html"))
    return "text/html; charset=utf-8";
  if (name.endsWith(".js"))
    return "application/javascript; charset=utf-8";
  if (name.endsWith(".css"))
    return "text/css; charset=utf-8";
  if (name.endsWith(".svg"))
    return "image/svg+xml";
  if (name.endsWith(".png"))
    return "image/png";
  if (name.endsWith(".ico"))
    return "image/x-icon";
  return "";
}

// Имя файла веб-страницы: без каталогов, только латиница, цифры, точка, дефис, подчёркивание
bool validWwwName(const String &name) {
  if (name.length() == 0 || name.length() > 31 || contentTypeFor(name)[0] == '\0')
    return false;
  for (size_t i = 0; i < name.length(); i++) {
    char c = name[i];
    if (!isalnum((unsigned char)c) && c != '.' && c != '-' && c != '_')
      return false;
  }
  return name[0] != '.';
}

bool streamWwwFile(const String &name) {
  File file = LittleFS.open("/" + name, "r");
  if (!file)
    return false;
  server.sendHeader("Cache-Control", "no-cache");
  server.streamFile(file, contentTypeFor(name));
  file.close();
  return true;
}

void handleRoot() {
  if (!streamWwwFile("index.html"))
    server.send_P(200, "text/html; charset=utf-8", FALLBACK_HTML);
}

// Файлы веб-страницы из LittleFS; неизвестные адреса API - ошибка в JSON
void handleNotFound() {
  String uri = server.uri();
  if (uri.startsWith("/api/")) {
    sendError(404, "нет такого метода");
    return;
  }
  String name = uri.substring(1);
  if (!validWwwName(name) || !streamWwwFile(name))
    server.send(404, "text/plain; charset=utf-8", "Не найдено");
}

// Upload callbacks run while parsing, before WebServer middleware.
bool flashBlockedDuringCalibration() {
  portENTER_CRITICAL(&protectionMux);
  const bool active = screenCalibrationTx;
  portEXIT_CRITICAL(&protectionMux);
  return active;
}

class PttRequestGuard : public Middleware {
public:
  bool run(WebServer &request, Callback next) override {
    if (!flashBlockedDuringCalibration() || request.method() == HTTP_GET || request.method() == HTTP_HEAD)
      return next();
    const String uri = request.uri();
    const bool writesFlash = uri == "/api/www" || uri == "/api/save" || uri == "/api/reset" ||
        uri == "/api/points.csv" || uri == "/api/tci" || uri == "/api/control" || uri == "/api/logs";
    const bool changesMeasurements = uri == "/api/measurements/calibration" || uri == "/api/measurements/power-calibration" || uri == "/api/protection/reset" ||
        (uri == "/api/measurements/screen-calibration" && request.arg("action") != "cancel");
    if (!writesFlash && !changesMeasurements) return next();
    request.send(409, "application/json", "{\"error\":\"PTT active\"}");
    return false;
  }
};
PttRequestGuard pttRequestGuard;

// Загрузка файлов веб-страницы: каждый пишется во временный файл и подменяет старый
void handleWwwUpload() {
  if (flashBlockedDuringCalibration()) {
    uploadError = "загрузка недоступна во время калибровки";
    return;
  }
  HTTPUpload &upload = server.upload();
  if (upload.status == UPLOAD_FILE_START) {
    uploadName = upload.filename;
    if (!validWwwName(uploadName)) {
      uploadError = "недопустимое имя файла: " + uploadName;
      return;
    }
    uploadFile = LittleFS.open("/" + uploadName + ".tmp", "w");
    if (!uploadFile)
      uploadError = "не удалось создать файл " + uploadName;
  } else if (upload.status == UPLOAD_FILE_WRITE) {
    if (uploadFile && uploadFile.write(upload.buf, upload.currentSize) != upload.currentSize)
      uploadError = "не хватило места для " + uploadName;
  } else if (upload.status == UPLOAD_FILE_END) {
    if (!uploadFile)
      return;
    uploadFile.close();
    if (uploadError.length() == 0) {
      LittleFS.remove("/" + uploadName);
      if (LittleFS.rename("/" + uploadName + ".tmp", "/" + uploadName))
        uploadCount++;
      else
        uploadError = "не удалось записать " + uploadName;
    }
    LittleFS.remove("/" + uploadName + ".tmp");
  } else if (upload.status == UPLOAD_FILE_ABORTED) {
    if (uploadFile)
      uploadFile.close();
    LittleFS.remove("/" + uploadName + ".tmp");
    uploadError = "загрузка прервана";
  }
}

void handleWwwDone() {
  if (uploadError.length() > 0)
    sendError(400, uploadError.c_str());
  else if (uploadCount == 0)
    sendError(400, "файлы не получены");
  else
    server.send(200, "application/json", "{\"files\":" + String(uploadCount) + "}");
  appLogPrintf("www upload: %d files %s\n", uploadCount, uploadError.c_str());
  uploadError = "";
  uploadCount = 0;
}

// on=1 - включить тестовый запрос PTT усилителя при разрешённой передаче,
// keep=1 - подтверждение от страницы, on=0 - закончить
void handleTable() {
  String json = "[";
  for (int i = 0; i < BANDS_COUNT; i++) {
    const Band &b = BANDS[i];
    if (i)
      json += ",";
    json += "{\"name\":\"" + String(b.name) + "\",\"points\":[";
    for (int f = b.fromKhz; f <= b.toKhz; f += TUNE_STEP_KHZ) {
      const Point *p = findPoint(f);
      if (!p)
        break;
      if (f != b.fromKhz)
        json += ",";
      json += "[" + String(f) + "," + String(p->cap) + "," + String(p->vario) + "," + (p->saved ? "1" : "0") + "," + String(p->sw) + "," + String(p->lf) + "]";
    }
    json += "]}";
  }
  json += "]";
  server.send(200, "application/json", json);
}

void handleSelect() {
  if (ampState == AMP_OFF) {
    sendError(409, "усилитель выключен");
    return;
  }
  if (controlsLocked()) {
    sendError(409, "идёт включение усилителя, управление заблокировано");
    return;
  }
  int freq = server.arg("freq").toInt();
  const Point *p = findPoint(freq);
  if (!p) {
    sendError(400, "неизвестная частота");
    return;
  }
  if (controlMode == ControlMode::Automatic) {
    if (!tuningMode) {
      sendError(409, "для выбора ячейки в авто включите режим настройки");
      return;
    }
    const TciStatus tci = tciReadStatus();
    if (tci.link != TciLink::Connected || !tci.radio.runningKnown || !tci.radio.running) {
      sendError(409, "нет связи с включённым трансивером");
      return;
    }
    if (transceiverTransmitting()) {
      sendError(409, "отпустите PTT перед сменой частоты трансивера");
      return;
    }
    const uint32_t request = tciSetFrequency(static_cast<uint32_t>(freq) * 1000);
    if (request == 0) {
      sendError(503, "не удалось отправить частоту трансиверу");
      return;
    }
    pendingRadioRequest = request;
    pendingRadioFreqKhz = freq;
    pendingRadioSince = millis();
    pendingRadioConnection = tci.connection;
    pendingRadioGeneration = tci.generation;
    radioFrequencyFailed = false;
    updatePtt();
    sendState();
    return;
  }
  currentFreqKhz = freq;
  retuneServos(p->cap, p->vario);
  setSwitch(p->sw);
  setLfBoost(p->lf == 1);
  appLogPrintf("freq %d kHz -> cap %d, vario %d, switch %d, lf %d\n", currentFreqKhz, currentCap, currentVario, currentSwitch, p->lf);
  sendState();
}

void handleMode() {
  if (server.arg("tuning").toInt() == 0)
    cancelRadioFrequency();
  if (tuningMode && server.arg("tuning").toInt() == 0 && controlMode == ControlMode::Automatic)
    autoAppliedFreqKhz = 0;
  tuningMode = server.arg("tuning").toInt() != 0;
  appLogPrintf("tuning mode %s\n", tuningMode ? "on" : "off");
  sendState();
}

// Ручное перемещение сервоприводов и переключение БМЗ в режиме настройки
void handleMove() {
  if (ampState == AMP_OFF) {
    sendError(409, "усилитель выключен");
    return;
  }
  if (controlsLocked()) {
    sendError(409, "идёт включение усилителя, управление заблокировано");
    return;
  }
  if (!tuningMode) {
    sendError(409, "режим настройки выключен");
    return;
  }
  if (!findPoint(currentFreqKhz)) {
    sendError(409, "частота не выбрана");
    return;
  }
  if (server.hasArg("freq") && server.arg("freq").toInt() != currentFreqKhz) {
    sendError(409, "ячейка уже изменилась, повторите настройку");
    return;
  }
  if (controlMode == ControlMode::Automatic && !automaticEditingAllowed()) {
    sendError(409, "дождитесь выбора ячейки по TCI и окончания перестройки");
    return;
  }
  int cap = server.hasArg("cap") ? server.arg("cap").toInt() : currentCap;
  int vario = server.hasArg("vario") ? server.arg("vario").toInt() : currentVario;
  int switchPosition = 0;
  if (server.hasArg("sw")) {
    switchPosition = server.arg("sw").toInt();
    if (switchPosition < 1 || switchPosition > SWITCH_POSITIONS) {
      sendError(400, "нет такого положения БМЗ");
      return;
    }
  }
  bool boost = lfBoost;
  if (server.hasArg("lf")) {
    if (transceiverTransmitting()) {
      sendError(409, "отпустите PTT перед переключением подстёжки НЧ");
      return;
    }
    boost = server.arg("lf").toInt() != 0;
  }
  if (switchPosition > 0 && !setSwitch(switchPosition)) {
    sendError(429, "очередь команд БМЗ заполнена");
    return;
  }
  if (server.hasArg("cap") || server.hasArg("vario"))
    cancelRetune();
  setLfBoost(boost);
  moveServos(cap, vario);
  sendState();
}

// Запоминает текущие положения сервоприводов и БМЗ для выбранной частоты
void handleSave() {
  if (server.hasArg("freq") && server.arg("freq").toInt() != currentFreqKhz) {
    sendError(409, "ячейка уже изменилась, повторите сохранение");
    return;
  }
  if (controlMode == ControlMode::Automatic && !automaticEditingAllowed()) {
    sendError(409, "дождитесь выбора ячейки по TCI и окончания перестройки");
    return;
  }
  Point *p = findPoint(currentFreqKhz);
  if (!tuningMode) {
    sendError(409, "режим настройки выключен");
    return;
  }
  if (!p || currentCap < 0 || currentVario < 0) {
    sendError(409, "частота не выбрана");
    return;
  }
  // без привода переключателя (нет связи) точку можно сохранить с БМЗ "не задано"
  if (currentSwitch < 1 && servoSwitchPos >= 0) {
    sendError(409, "не выбрано положение БМЗ");
    return;
  }
  Point previous = *p;
  p->cap = currentCap;
  p->vario = currentVario;
  p->sw = currentSwitch;
  p->lf = lfBoost ? 1 : 0;
  p->saved = true;
  if (!storeSavedPoints()) {
    *p = previous;
    sendError(500, "не удалось записать во flash-память");
    return;
  }
  appLogPrintf("saved %d kHz: cap %d, vario %d, switch %d, lf %d\n", p->freqKhz, p->cap, p->vario, p->sw, p->lf);
  sendState();
}

// Удаляет сохранённую настройку выбранной частоты, сервоприводы не двигает
void handleReset() {
  if (server.hasArg("freq") && server.arg("freq").toInt() != currentFreqKhz) {
    sendError(409, "ячейка уже изменилась, повторите сброс");
    return;
  }
  if (controlMode == ControlMode::Automatic && !automaticEditingAllowed()) {
    sendError(409, "дождитесь выбора ячейки по TCI и окончания перестройки");
    return;
  }
  Point *p = findPoint(currentFreqKhz);
  const Band *band = findBand(currentFreqKhz);
  if (!tuningMode) {
    sendError(409, "режим настройки выключен");
    return;
  }
  if (!p || !band) {
    sendError(409, "частота не выбрана");
    return;
  }
  Point previous = *p;
  setDefaults(*p, *band);
  if (!storeSavedPoints()) {
    *p = previous;
    sendError(500, "не удалось записать во flash-память");
    return;
  }
  appLogPrintf("reset %d kHz\n", p->freqKhz);
  sendState();
}

void handleExport() {
  server.sendHeader("Content-Disposition", "attachment; filename=\"tubeamp-points.csv\"");
  server.send(200, "text/csv; charset=utf-8", pointsCsv());
}

// Заменяет все сохранённые точки содержимым присланной таблицы
void handleImport() {
  if (!tuningMode) {
    sendError(409, "режим настройки выключен");
    return;
  }
  static Point previous[MAX_POINTS];
  memcpy(previous, points, sizeof(points));
  buildPoints();
  String text = server.arg("plain");
  int loaded = 0;
  int start = 0;
  while (start < (int)text.length()) {
    int end = text.indexOf('\n', start);
    if (end < 0)
      end = text.length();
    if (parsePointLine(text.substring(start, end)))
      loaded++;
    start = end + 1;
  }
  if (loaded == 0) {
    memcpy(points, previous, sizeof(points));
    sendError(400, "в файле нет ни одной точки");
    return;
  }
  if (!storeSavedPoints()) {
    memcpy(points, previous, sizeof(points));
    sendError(500, "не удалось записать во flash-память");
    return;
  }
  appLogPrintf("imported %d points\n", loaded);
  autoAppliedFreqKhz = 0;
  server.send(200, "application/json", "{\"loaded\":" + String(loaded) + "}");
}

void handlePower() {
  if (server.hasArg("force")) {
    sendError(400, "Параметр force больше не поддерживается");
    return;
  }
  if (server.arg("on").toInt() != 0) {
    if (ampState == AMP_COOLING) {
      sendError(409, "Включение недоступно во время охлаждения");
      return;
    }
    ampPowerOn();
  } else {
    ampPowerOff();
  }
  sendState();
}

void handleProtectionReset() {
  if (!protectionInterruptsReady || xPortGetCoreID() != protectionInterruptCore) {
    sendError(409, "прерывания защиты не работают");
    return;
  }
  if (!protectionLatched) {
    sendError(409, "защита не срабатывала");
    return;
  }
  portENTER_CRITICAL(&protectionMux);
  const uint32_t resetGeneration = protectionGeneration;
  const bool eventPending = pendingProtectionIsrReasons != 0;
  portEXIT_CRITICAL(&protectionMux);
  if (eventPending) {
    sendError(409, "событие защиты ещё не обработано");
    return;
  }
  if (protectionInput.active || digitalRead(INPUT_PROTECTION_PIN) == INPUT_ACTIVE_LEVEL ||
      digitalRead(INA_CRITICAL_PIN) == LOW) {
    sendError(409, "сигнал защиты ещё активен");
    return;
  }
  if ((criticalCauses & ~PROTECTION_CAUSE_GPIO43) != 0 || criticalUnknown) {
    const MeasurementValue anode = measurements.anode();
    const MeasurementValue screen = measurements.screenRaw();
    const uint32_t now = millis();
    if (!measurements.anodeLimitReady() || !anode.valid || now - anode.sampledAt > 500 ||
        (measurementCalibration.idleValid && (!measurements.screenLimitReady() ||
         !screen.valid || now - screen.sampledAt > 500))) {
      sendError(409, "нет достоверных данных датчиков для сброса");
      return;
    }
    if (anode.value + measurementCalibration.anodeOffset > 900.0f ||
        (measurementCalibration.idleValid && screen.value + measurementCalibration.screenOffset -
         measurementCalibration.screenIdle >= 70.0f)) {
      sendError(409, "ток всё ещё выше порога защиты");
      return;
    }
  }
  portENTER_CRITICAL(&protectionMux);
  if (protectionGeneration != resetGeneration || pendingProtectionIsrReasons != 0 ||
      (GPIO.status & BIT(INA_CRITICAL_PIN)) != 0 ||
      (GPIO.status1.val & BIT(INPUT_PROTECTION_PIN - 32)) != 0 ||
      (GPIO.in & BIT(INA_CRITICAL_PIN)) == 0 ||
      (GPIO.in1.val & BIT(INPUT_PROTECTION_PIN - 32)) == 0) {
    portEXIT_CRITICAL(&protectionMux);
    sendError(409, "новое событие защиты во время сброса");
    return;
  }
  protectionLatched = false;
  protectionIsrReasons = 0;
  firstTripUs = 0;
  criticalCauses = 0;
  criticalUnknown = false;
  portEXIT_CRITICAL(&protectionMux);
  if (ampState == AMP_READY) {
    relayHv = setRelay(RELAY_3000V_TO_TUBE_PIN, true);
  }
  updatePtt();
  portENTER_CRITICAL(&protectionMux);
  const bool newEvent = protectionGeneration != resetGeneration ||
    pendingProtectionIsrReasons != 0 || protectionIsrReasons != 0 ||
    (GPIO.status & BIT(INA_CRITICAL_PIN)) != 0 ||
    (GPIO.status1.val & BIT(INPUT_PROTECTION_PIN - 32)) != 0 ||
    (GPIO.in & BIT(INA_CRITICAL_PIN)) == 0 ||
    (GPIO.in1.val & BIT(INPUT_PROTECTION_PIN - 32)) == 0;
  portEXIT_CRITICAL(&protectionMux);
  if (newEvent) {
    protectionLatched = true;
    relayHv = false;
    relayPttAvailable = false;
    setRelay(RELAY_3000V_TO_TUBE_PIN, false);
    setRelay(RELAY_PTT_AVAILABLE_PIN, false);
    sendError(409, "новое событие защиты во время сброса");
    return;
  }
  protectionPeaks.clear();
  appLogPrintf("amp: protection reset");
  sendState();
}

// Сервис: привести только вал серво к углу 0°. Логическая позиция после приезда неизвестна.
void handleSwitchZero() {
  if (controlMode == ControlMode::Automatic &&
      !switchCalibrationAllowedInAuto()) {
    sendError(409, "для калибровки в авто включите настройку и отпустите PTT");
    return;
  }
  if (switchCalibLocked()) {
    sendError(409, "идёт включение усилителя, управление заблокировано");
    return;
  }
  if (servoSwitchPos < 0) {
    sendError(503, "нет связи с приводом БМЗ");
    return;
  }
  if (!requestSwitchZeroFromPanel()) {
    sendError(429, "очередь команд БМЗ заполнена");
    return;
  }
  appLogPrintf("switch: service request queued: move in one direction to next 0 degrees");
  sendState();
}

// Прокрутка переключателя на одно положение; запрос сохраняется в FIFO при занятом приводе.
void handleSwitchJog() {
  if (controlMode == ControlMode::Automatic &&
      !switchCalibrationAllowedInAuto()) {
    sendError(409, "для калибровки в авто включите настройку и отпустите PTT");
    return;
  }
  if (switchCalibLocked()) {
    sendError(409, "идёт включение усилителя, управление заблокировано");
    return;
  }
  const String dir = server.arg("dir");
  if (dir != "next" && dir != "prev") {
    sendError(400, "укажите dir=next или dir=prev");
    return;
  }
  const SwitchCommandType type = dir == "next" ? SWITCH_CMD_NEXT : SWITCH_CMD_PREVIOUS;
  if (!enqueueSwitchCommand(type, 0)) {
    sendError(429, "очередь команд БМЗ заполнена");
    return;
  }
  appLogPrintf("switch: service request queued: %s", dir.c_str());
  sendState();
}

void handleSwitchHome() {
  if (controlMode == ControlMode::Automatic && !switchCalibrationAllowedInAuto()) {
    sendError(409, "для калибровки в авто включите настройку и отпустите PTT");
    return;
  }
  if (switchCalibLocked()) {
    sendError(409, "идёт включение усилителя, управление заблокировано");
    return;
  }
  if (servoSwitchPos < 0) {
    sendError(503, "нет связи с приводом БМЗ");
    return;
  }
  if (!requestSwitchHomeFromPanel()) {
    sendError(429, "очередь команд БМЗ заполнена");
    return;
  }
  appLogPrintf("switch: service request queued: one-way reed search");
  sendState();
}

// Сервис: опрашивает все ID на шине и возвращает найденные приводы с их положением
void handleServoScan() {
  String json = "{\"servos\":[";
  int found = 0;
  for (int id = 0; id <= STS_MAX_ID; id++) {
    if (!stsPing(id))
      continue;
    if (found++)
      json += ",";
    json += "{\"id\":" + String(id) + ",\"pos\":" + String(stsReadPosition(id)) + "}";
  }
  json += "]}";
  appLogPrintf("servo scan: %d found\n", found);
  server.send(200, "application/json", json);
}

// Сервис: меняет ID привода (номер хранится в EEPROM привода)
void handleServoId() {
  int from = server.arg("from").toInt();
  int to = server.arg("to").toInt();
  if (!server.hasArg("from") || !server.hasArg("to") || from < 0 || from > STS_MAX_ID || to < 0 || to > STS_MAX_ID) {
    sendError(400, "ID должен быть от 0 до 253");
    return;
  }
  if (from == to) {
    sendError(400, "старый и новый ID совпадают");
    return;
  }
  if (!stsPing(from)) {
    sendError(409, ("привод с ID " + String(from) + " не отвечает").c_str());
    return;
  }
  if (stsPing(to)) {
    sendError(409, ("ID " + String(to) + " уже занят другим приводом").c_str());
    return;
  }
  stsWriteByte(from, STS_REG_LOCK, 0);
  stsWriteByte(from, STS_REG_ID, to);
  stsWriteByte(to, STS_REG_LOCK, 1);
  if (!stsPing(to)) {
    sendError(500, ("привод не отвечает на новом ID " + String(to)).c_str());
    return;
  }
  appLogPrintf("servo ID %d -> %d\n", from, to);
  server.send(200, "application/json", "{\"id\":" + String(to) + "}");
}

#if USE_ETHERNET
void onNetworkEvent(arduino_event_id_t event) {
  switch (event) {
    case ARDUINO_EVENT_ETH_START:
      ETH.setHostname(HOSTNAME);
      break;
    case ARDUINO_EVENT_ETH_CONNECTED:
      appLogPrintf("ETH link up");
      break;
    case ARDUINO_EVENT_ETH_GOT_IP:
      appLogPrintf("IP: %s", ETH.localIP().toString().c_str());
      break;
    case ARDUINO_EVENT_ETH_LOST_IP:
      appLogPrintf("ETH lost IP");
      break;
    case ARDUINO_EVENT_ETH_DISCONNECTED:
      appLogPrintf("ETH link down");
      break;
    default:
      break;
  }
}

void setupNetwork() {
  Network.onEvent(onNetworkEvent);
  SPI.begin(ETH_SCK_PIN, ETH_MISO_PIN, ETH_MOSI_PIN);
  if (!ETH.begin(ETH_PHY_W5500, ETH_W5500_ADDR, ETH_CS_PIN, ETH_IRQ_PIN, ETH_RST_PIN, SPI))
    appLogPrintf("ETH init failed");
}
#else
void onNetworkEvent(arduino_event_id_t event) {
  switch (event) {
    case ARDUINO_EVENT_WIFI_STA_GOT_IP:
      appLogPrintf("IP: %s", WiFi.localIP().toString().c_str());
      break;
    case ARDUINO_EVENT_WIFI_STA_DISCONNECTED:
      appLogPrintf("WiFi disconnected");
      break;
    default:
      break;
  }
}

void setupNetwork() {
  Network.onEvent(onNetworkEvent);
  WiFi.mode(WIFI_STA);
  WiFi.setHostname(HOSTNAME);
  WiFi.setAutoReconnect(true);
  WiFi.setSleep(false);  // энергосбережение радио даёт задержки ответа до сотен мс
  WiFi.begin(WIFI_SSID, WIFI_PASS);
  appLogPrintf("Connecting to %s\n", WIFI_SSID);
}
#endif

void setup() {
  Serial.begin(115200);
#if ARDUINO_USB_CDC_ON_BOOT
  // без этого вывод лога в USB-порт подвешивает прошивку, когда монитор порта не открыт
  Serial.setTxTimeoutMs(0);
#endif
  Serial1.begin(SERVO_BAUD, SERIAL_8N1, SERVO_RX_PIN, SERVO_TX_PIN);

  // уровень выставляем до включения выходов, чтобы реле не дёрнулись при старте
  const int relayPins[] = {RELAY_POWER_PIN, RELAY_SOFTSTART_PIN, RELAY_220V_TO_ANOD_PIN,
                           RELAY_LF_BOOST_PIN, RELAY_3000V_TO_TUBE_PIN, RELAY_PTT_AVAILABLE_PIN};
  for (int pin : relayPins) {
    setRelay(pin, false);
    pinMode(pin, OUTPUT);
    setRelay(pin, false);
  }
  pinMode(INA_CRITICAL_PIN, INPUT_PULLUP);
  pinMode(protectionInput.pin, INPUT_PULLUP);
  protectionLatched = true;
  protectionInput.raw = protectionInput.active = digitalRead(protectionInput.pin) == INPUT_ACTIVE_LEVEL;
  if (!initializeCriticalProtectionInterrupts())
    appLogPrintf("protection: GPIO ISR setup failed; outputs remain inhibited");
  screenCalibrationTimerReady = initializeScreenCalibrationTimer();
  pttMonitorReady = initializePttMonitor();
  if (!pttMonitorReady)
    appLogPrintf("PTT monitor: GPIO ISR setup failed; PTT inhibited");
#if SWITCH_HOME_ENABLED
  pinMode(SWITCH_HOME_PIN, INPUT_PULLUP);
  switchHomeRaw = false;
  switchHomeActive = false;
  switchHomeSince = millis();
#endif

  powerHistoryStorageOk = prefs.begin(PREFS_NAMESPACE, false);
  const bool historyKnown = powerHistoryStorageOk && loadPowerHistory();
  if (!historyKnown || powerHistoryFlags != 0) {
    // A missing or invalid record is indistinguishable from lost history.
    // Restore only fan power; PTT, anode and HV remain inhibited.
    pttCooling.markUnknown();
    setAmpState(AMP_COOLING);
    setRelay(RELAY_POWER_PIN, true);
    relayPower = true;
    appLogPrintf("amp: restoring cooling after restart");
  }
  if (MEASUREMENTS_ENABLED) measurements.begin(measurementConfig);
  loadMeasurementCalibration();
  loadPowerScale();
  appLogBegin(prefs.getBool("logging", false));
  appLogPrintf("boot: API %d, reset reason %d", WWW_API_VERSION, static_cast<int>(esp_reset_reason()));
  buildPoints();
  loadSavedPoints();
  initializeSwitchControl();
  loadTciSettings();
  controlMode = prefs.getBool("auto", false) ? ControlMode::Automatic : ControlMode::Manual;
  appLogPrintf("control: %s", controlMode == ControlMode::Automatic ? "auto" : "manual");

  appLogPrintf("network: starting %s", USE_ETHERNET ? "Ethernet" : "Wi-Fi");
  setupNetwork();
  tciAvailable = tciBegin(tciSettings);
  if (!tciAvailable)
    appLogPrintf("TCI: could not create task or queues");

  if (LittleFS.begin(true))
    appLogPrintf("LittleFS: %u of %u bytes used\n", (unsigned)LittleFS.usedBytes(), (unsigned)LittleFS.totalBytes());
  else
    appLogPrintf("LittleFS mount failed");

  server.addMiddleware(&pttRequestGuard);
  server.on("/", HTTP_GET, handleRoot);
  server.on("/api/www", HTTP_POST, handleWwwDone, handleWwwUpload);
  server.onNotFound(handleNotFound);
  server.on("/api/table", HTTP_GET, handleTable);
  server.on("/api/state", HTTP_GET, sendState);
  server.on("/api/tci", HTTP_POST, handleTciSettings);
  server.on("/api/control", HTTP_POST, handleControlMode);
  server.on("/api/logs", HTTP_GET, handleLogs);
  server.on("/api/logs", HTTP_POST, handleLogging);
  server.on("/api/logs/download", HTTP_GET, handleLogs);
  server.on("/api/select", HTTP_POST, handleSelect);
  server.on("/api/mode", HTTP_POST, handleMode);
  server.on("/api/move", HTTP_POST, handleMove);
  server.on("/api/save", HTTP_POST, handleSave);
  server.on("/api/reset", HTTP_POST, handleReset);
  server.on("/api/points.csv", HTTP_GET, handleExport);
  server.on("/api/points.csv", HTTP_POST, handleImport);
  server.on("/api/power", HTTP_POST, handlePower);
  server.on("/api/protection/reset", HTTP_POST, handleProtectionReset);
  server.on("/api/measurements/calibration", HTTP_POST, handleMeasurementCalibration);
  server.on("/api/measurements/power-calibration", HTTP_POST, handlePowerCalibration);
  server.on("/api/measurements/screen-calibration", HTTP_POST, handleScreenCalibration);
  server.on("/api/servo/scan", HTTP_POST, handleServoScan);
  server.on("/api/servo/id", HTTP_POST, handleServoId);
  server.on("/api/switch/zero", HTTP_POST, handleSwitchZero);
  server.on("/api/switch/home", HTTP_POST, handleSwitchHome);
  server.on("/api/switch/jog", HTTP_POST, handleSwitchJog);
  server.begin();
  appLogPrintf("HTTP: server ready on port 80");
}

void loop() {
  updatePttCooling();
  updateCriticalProtection();
  freezeProtectionPeaks();
  pollProtectionMeters();
  updateScreenCalibration();
  updateCriticalProtection();
  freezeProtectionPeaks();
  updateAutomaticControl();
  updateAmp();
  pollServos();
  updateSwitch();
  updateRetune();
  server.handleClient();
}
