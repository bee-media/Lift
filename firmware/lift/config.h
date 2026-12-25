// Пины, настройки и их хранение во флеше.
#pragma once
#include <Arduino.h>
#include <Preferences.h>
#include <time.h>
#include <sys/time.h>

#define FW_VERSION "1.0.0"
#define MAX_FLOORS 25

// ---------- Пины ESP32-S3 (GPIO26..37 не используем: флеш/PSRAM; GPIO0,3,45,46: strapping) ----------
#define PIN_SDA      8    // I2C к четырём MCP23017
#define PIN_SCL      9
#define PIN_ENC_A    4    // энкодер N20, канал A (питание энкодера 3,3 В)
#define PIN_ENC_B    5    // канал B
#define PIN_MOT_IN1  6    // DRV8833 IN1
#define PIN_MOT_IN2  7    // DRV8833 IN2
#define PIN_LED_DATA 15   // цепочка WS2812 через 74AHCT125
#define PIN_ESTOP    11   // необязательная кнопка аварийного стопа (замыкает на GND)
#define HAVE_ESTOP   0    // поставьте 1, если кнопка установлена

// ---------- Адреса MCP23017 ----------
// 0x20 кнопки, 0x22 датчики Холла:  A0..A6 = этажи 1..7, B0..B5 = этажи 9..14, B6 = этаж 8
// 0x21 кнопки, 0x23 датчики Холла:  A0..A6 = этажи 17..23, B0 = 25, B1 = 15, B2 = 16, B3 = 24
// Выводы A7 и B7 не используем: по документации Microchip (DS20001952D) у MCP23017 это только выходы,
// вход на них может сбивать шину I2C. Поэтому на пару модулей приходится 14 этажей, а не 16.
#define MCP_BTN_LO 0x20
#define MCP_BTN_HI 0x21
#define MCP_HALL_LO 0x22
#define MCP_HALL_HI 0x23
#define FLOORS_LOW  14   // до стольких этажей хватает модулей 0x20 и 0x22

// Бит этажа в паре модулей: 0..7 = порт A, 8..15 = порт B младшего модуля, 16..31 = то же у старшего.
static const uint8_t FLOOR_BIT[MAX_FLOORS] = {
  0, 1, 2, 3, 4, 5, 6,          // 1..7
  14,                           // 8
  8, 9, 10, 11, 12, 13,         // 9..14
  25, 26,                       // 15, 16
  16, 17, 18, 19, 20, 21, 22,   // 17..23
  27, 24                        // 24, 25
};

// ---------- Настройки (всё меняется из веб-панели) ----------
struct Settings {
  uint32_t magic;
  uint8_t floors;
  uint8_t mode;            // 0 = попутный вниз, 1 = по очереди, 2 = попутный в обе стороны
  float vmax;              // мм/с
  float accel;             // мм/с^2
  float creep;             // мм/с, скорость подхода
  float dwell;             // с
  bool parkEnabled;
  uint8_t parkFloor;       // 1..floors
  float parkIdle;          // с
  float longPress;         // с
  bool priorityOn;
  char prioMask[MAX_FLOORS + 1];
  uint8_t brightness;      // %
  bool night;
  bool demo;
  bool slowmo;
  int8_t faultHall;        // -1 = нет; иначе номер этажа (с 0), датчик «сломан» для урока
  float pitch;             // мм между этажами
  float hallZone;          // мм, ширина зоны срабатывания по умолчанию
  float cpm;               // импульсов энкодера на 1 мм
  bool invMotor;
  bool invEnc;
  bool invHall;
  float kp;                // регулятор скорости: % мощности на мм/с ошибки
  float ki;
  char hostname[24];
  char ssid[33];
  char pass[65];
};

static const uint32_t SETTINGS_MAGIC = 0x4C494654 + sizeof(Settings);

static Settings settingsDefaults() {
  Settings s;
  memset(&s, 0, sizeof(s));
  s.magic = SETTINGS_MAGIC;
  s.floors = 5; s.mode = 0;
  s.vmax = 120; s.accel = 300; s.creep = 25; s.dwell = 3;
  s.parkEnabled = false; s.parkFloor = 1; s.parkIdle = 60; s.longPress = 5;
  s.priorityOn = false;
  s.brightness = 40; s.night = false; s.demo = false; s.slowmo = false; s.faultHall = -1;
  s.pitch = 100; s.hallZone = 12;
  s.cpm = 23.0f;           // 7 имп/оборот * 4 фронта * редуктор 100:1 / окружность шкива 121 мм
  s.invMotor = false; s.invEnc = false; s.invHall = false;
  s.kp = 1.2f; s.ki = 0.8f;
  strcpy(s.hostname, "lift");
  return s;
}

// Калибровка: где на самом деле стоят центры датчиков.
struct CalData {
  uint32_t magic;
  bool done;
  float cpm;
  float center[MAX_FLOORS];   // мм от 1-го этажа
  float half[MAX_FLOORS];     // половина ширины зоны, мм
};
static const uint32_t CAL_MAGIC = 0x43414C00 + sizeof(CalData);

// Этажность и дом должны быть согласованы всегда, в том числе во флеше: иначе после перезагрузки
// лифт поедет «домой» на этаж, которого нет.
static void settingsClamp(Settings& s) {
  s.floors = constrain(s.floors, 2, MAX_FLOORS);
  s.parkFloor = constrain(s.parkFloor, 1, s.floors);
}

// Preferences везде локальные: во флеш пишут и веб, и задача контроля, общий объект они бы закрывали друг у друга.
static void settingsLoad(Settings& s) {
  s = settingsDefaults();
  Preferences prefs;
  prefs.begin("lift", true);
  Settings tmp;
  if (prefs.getBytesLength("cfg") == sizeof(Settings)) {
    prefs.getBytes("cfg", &tmp, sizeof(Settings));
    if (tmp.magic == SETTINGS_MAGIC) s = tmp;
  }
  prefs.end();
  settingsClamp(s);
}

static void settingsSave(const Settings& s) {
  Preferences prefs;
  prefs.begin("lift", false);
  prefs.putBytes("cfg", &s, sizeof(Settings));
  prefs.end();
}

// Положения этажей без калибровки: через равный шаг.
static void calNominal(CalData& c, const Settings& s) {
  memset(&c, 0, sizeof(c));
  c.magic = CAL_MAGIC; c.done = false; c.cpm = s.cpm;
  for (int i = 0; i < MAX_FLOORS; i++) { c.center[i] = i * s.pitch; c.half[i] = s.hallZone / 2; }
}

static void calLoad(CalData& c, const Settings& s) {
  calNominal(c, s);
  Preferences prefs;
  prefs.begin("lift", true);
  CalData tmp;
  if (prefs.getBytesLength("cal") == sizeof(CalData)) {
    prefs.getBytes("cal", &tmp, sizeof(CalData));
    if (tmp.magic == CAL_MAGIC && tmp.done) c = tmp;
  }
  prefs.end();
}

static void calSave(const CalData& c) {
  Preferences prefs;
  prefs.begin("lift", false);
  prefs.putBytes("cal", &c, sizeof(CalData));
  prefs.end();
}

// Пароль точки доступа LIFT-Setup лежит в отдельной области памяти ("liftsec"), поэтому
// «заводской сброс» его не стирает и не открывает сеть соседям. Пустой пароль = точка открыта.
static String apPassLoad() {
  Preferences p;
  p.begin("liftsec", true);
  String s = p.getString("ap", "");
  p.end();
  return s;
}

static void apPassSave(const String& s) {
  Preferences p;
  p.begin("liftsec", false);
  p.putString("ap", s);
  p.end();
}

// Режим «без энкодера»: временный, пока мотор без датчика оборотов. Хранится отдельно ("liftmot"),
// чтобы не сбрасывать остальные настройки при добавлении. g_openGain = % мощности на 1 мм/с скорости.
// g_minDuty = минимальная мощность без энкодера, %: редукторный мотор не трогается с места ниже ~25–30 %.
static volatile bool g_useEnc = true;
static volatile float g_openGain = 0.45f;
static volatile float g_minDuty = 30.0f;
// Плавность движения (отдельная область, чтобы не стирать остальные настройки):
// g_decel: торможение, мм/с^2; g_approach: путь подхода на малой скорости, мм;
// g_runDuty: минимальная мощность без энкодера уже на ходу, %. Страгивание требует g_minDuty, а катить
// кабину можно и на меньшей мощности: после короткого толчка мощность снижается, и подход получается медленнее.
static volatile float g_decel = 300.0f;
static volatile float g_approach = 3.0f;
static volatile float g_runDuty = 30.0f;

static void motorOptLoad() {
  Preferences p;
  p.begin("liftmot", true);
  g_useEnc = p.getBool("enc", true);
  g_openGain = p.getFloat("gain", 0.45f);
  g_minDuty = p.getFloat("mind", 30.0f);
  g_decel = p.getFloat("dec", 300.0f);
  g_approach = p.getFloat("appr", 3.0f);
  g_runDuty = p.getFloat("rund", 30.0f);
  p.end();
}

static void motorOptSave() {
  Preferences p;
  p.begin("liftmot", false);
  p.putBool("enc", g_useEnc);
  p.putFloat("gain", g_openGain);
  p.putFloat("mind", g_minDuty);
  p.putFloat("dec", g_decel);
  p.putFloat("appr", g_approach);
  p.putFloat("rund", g_runDuty);
  p.end();
}

// Ночная подсветка по расписанию. Отдельная область ("liftnight"), чтобы добавление этих полей
// не стирало остальные настройки (в том числе домашний Wi-Fi) при обновлении прошивки.
// Время на лифте: от браузера (панель сама присылает) или NTP; без часов расписание не работает.
static volatile bool g_nightAuto = false;
static volatile uint16_t g_nightFrom = 21 * 60;   // минут от полуночи
static volatile uint16_t g_nightTo = 7 * 60;
static volatile uint8_t g_nightBright = 10;       // яркость ночью, %
static volatile int16_t g_tzMin = 180;            // часовой пояс, минут от UTC

static void nightLoad() {
  Preferences p;
  p.begin("liftnight", true);
  g_nightAuto = p.getBool("auto", false);
  g_nightFrom = p.getUShort("from", 21 * 60);
  g_nightTo = p.getUShort("to", 7 * 60);
  g_nightBright = p.getUChar("bri", 10);
  g_tzMin = p.getShort("tz", 180);
  p.end();
}

static void nightSave() {
  Preferences p;
  p.begin("liftnight", false);
  p.putBool("auto", g_nightAuto);
  p.putUShort("from", g_nightFrom);
  p.putUShort("to", g_nightTo);
  p.putUChar("bri", g_nightBright);
  p.putShort("tz", g_tzMin);
  p.end();
}

// Минут от полуночи по местному времени или -1, если часы ещё не заданы.
static int clockMinutes() {
  time_t now = time(nullptr);
  if (now < 1700000000) return -1;
  long local = (long)now + (long)g_tzMin * 60L;
  long m = (local / 60) % 1440;
  if (m < 0) m += 1440;
  return (int)m;
}

// Попадает ли время m в окно [from, to); окно может переходить через полночь. Как Dispatcher.inWindow в dispatcher.js.
static bool inWindow(int m, int from, int to) {
  if (from == to) return false;
  if (from < to) return m >= from && m < to;
  return m >= from || m < to;
}

static bool nightScheduled() {
  if (!g_nightAuto) return false;
  int m = clockMinutes();
  return m >= 0 && inWindow(m, g_nightFrom, g_nightTo);
}

static void factoryReset() {
  Preferences prefs;
  prefs.begin("lift", false);
  prefs.clear();
  prefs.end();
  Preferences p;
  p.begin("liftmot", false);
  p.clear();
  p.end();
  Preferences q;
  q.begin("liftnight", false);
  q.clear();
  q.end();
  g_useEnc = true;
  g_openGain = 0.45f;
  g_minDuty = 30.0f;
  g_decel = 300.0f; g_approach = 3.0f; g_runDuty = 30.0f;
  g_nightAuto = false; g_nightFrom = 21 * 60; g_nightTo = 7 * 60; g_nightBright = 10;
}
