// Железо: энкодер, мотор (DRV8833), расширители MCP23017, светодиоды WS2812.
// Нужно ядро esp32 версии 3.x (ledcAttach) и библиотека Adafruit NeoPixel 1.12.4 или новее.
#pragma once
#include <Wire.h>
#include <Adafruit_NeoPixel.h>
#include "driver/gpio.h"
#include "esp_intr_alloc.h"
#include "soc/gpio_reg.h"
#include "soc/soc.h"
#include "config.h"

// ---------- Энкодер (квадратурный, x4, в прерывании) ----------
static volatile int32_t g_enc = 0;
static volatile uint8_t g_encPrev = 0;

// В прерывании нельзя трогать флеш: когда Wi-Fi или NVS пишут во флеш, кэш отключён.
// Поэтому таблица лежит в RAM (DRAM_ATTR), а входы читаются прямо из регистра GPIO.
static const DRAM_ATTR int8_t ENC_TABLE[16] = { 0, 1, -1, 0, -1, 0, 0, 1, 1, 0, 0, -1, 0, -1, 1, 0 };

static void IRAM_ATTR encIsr(void*) {
  uint32_t in = REG_READ(GPIO_IN_REG);
  uint8_t s = (uint8_t)((((in >> PIN_ENC_A) & 1) << 1) | ((in >> PIN_ENC_B) & 1));
  int32_t v = g_enc;
  g_enc = v + ENC_TABLE[(g_encPrev << 2) | s];
  g_encPrev = s;
}

// ---------- MCP23017 ----------
static bool mcpOk[4] = { false, false, false, false };
static const uint8_t MCP_ADDR[4] = { MCP_BTN_LO, MCP_BTN_HI, MCP_HALL_LO, MCP_HALL_HI };

static bool mcpWrite(uint8_t addr, uint8_t reg, uint8_t v) {
  Wire.beginTransmission(addr);
  Wire.write(reg);
  Wire.write(v);
  return Wire.endTransmission() == 0;
}

static bool mcpRead16(uint8_t addr, uint16_t& out) {
  Wire.beginTransmission(addr);
  Wire.write((uint8_t)0x12);  // GPIOA, затем автоматически GPIOB
  if (Wire.endTransmission(false) != 0) return false;
  if (Wire.requestFrom(addr, (uint8_t)2) != 2) return false;
  uint8_t a = Wire.read();
  uint8_t b = Wire.read();
  out = a | ((uint16_t)b << 8);
  return true;
}

static uint32_t g_rawBtn = 0xFFFFFFFF;   // 1 = отпущено
static uint32_t g_rawHall = 0xFFFFFFFF;  // 1 = магнита нет (A3144 тянет вниз при магните)
static uint16_t g_i2cFails = 0;          // неудачных опросов подряд
static uint32_t g_i2cFailSince = 0;      // когда начались неудачи, мс

// ---------- Светодиоды ----------
static Adafruit_NeoPixel g_strip(MAX_FLOORS, PIN_LED_DATA, NEO_GRB + NEO_KHZ800);

namespace HW {

// Опрос и настройка расширителей. Можно вызывать повторно (например, после починки проводов).
// g_found: все адреса, отозвавшиеся на шине I2C (для понятного сообщения об ошибке).
static uint8_t g_found[16];
static int g_foundN = 0;

static void probeExpanders() {
  g_foundN = 0;
  for (uint8_t a = 0x08; a < 0x78 && g_foundN < 16; a++) {
    Wire.beginTransmission(a);
    if (Wire.endTransmission() == 0) g_found[g_foundN++] = a;
  }
  for (int i = 0; i < 4; i++) {
    bool ok = mcpWrite(MCP_ADDR[i], 0x14, 0x00);  // OLATA: на A7 и B7 (выходы) ноль, кнопка на GND им не страшна
    ok = ok && mcpWrite(MCP_ADDR[i], 0x15, 0x00);  // OLATB
    ok = ok && mcpWrite(MCP_ADDR[i], 0x00, 0x7F);  // IODIRA: A0..A6 входы, A7 выход
    ok = ok && mcpWrite(MCP_ADDR[i], 0x01, 0x7F);  // IODIRB: B0..B6 входы, B7 выход
    ok = ok && mcpWrite(MCP_ADDR[i], 0x0C, 0x7F);  // GPPUA: подтяжки
    ok = ok && mcpWrite(MCP_ADDR[i], 0x0D, 0x7F);  // GPPUB
    mcpOk[i] = ok;
  }
}

static void begin() {
  Wire.begin(PIN_SDA, PIN_SCL, 400000);
  probeExpanders();
  pinMode(PIN_ENC_A, INPUT_PULLUP);
  pinMode(PIN_ENC_B, INPUT_PULLUP);
  g_encPrev = (gpio_get_level((gpio_num_t)PIN_ENC_A) << 1) | gpio_get_level((gpio_num_t)PIN_ENC_B);
  // Не attachInterrupt: ядро Arduino ставит обработчик без флага IRAM, и пока флеш занят (сохранение настроек),
  // прерывание ждёт, а импульсы теряются.
  gpio_install_isr_service(ESP_INTR_FLAG_IRAM);
  for (int pin : { PIN_ENC_A, PIN_ENC_B }) {
    gpio_set_intr_type((gpio_num_t)pin, GPIO_INTR_ANYEDGE);
    gpio_isr_handler_add((gpio_num_t)pin, encIsr, nullptr);
  }

  ledcAttach(PIN_MOT_IN1, 20000, 10);
  ledcAttach(PIN_MOT_IN2, 20000, 10);
  ledcWrite(PIN_MOT_IN1, 0);
  ledcWrite(PIN_MOT_IN2, 0);

#if HAVE_ESTOP
  pinMode(PIN_ESTOP, INPUT_PULLUP);
#endif
  g_strip.begin();
  g_strip.clear();
  g_strip.show();
}

// Читает кнопки и датчики. Возвращает false при сбое шины.
static bool readInputs() {
  bool ok = true;
  uint16_t v;
  for (int i = 0; i < 4; i++) {
    if (!mcpOk[i]) continue;
    if (mcpRead16(MCP_ADDR[i], v)) {
      if (i == 0) g_rawBtn = (g_rawBtn & 0xFFFF0000) | v;
      if (i == 1) g_rawBtn = (g_rawBtn & 0x0000FFFF) | ((uint32_t)v << 16);
      if (i == 2) g_rawHall = (g_rawHall & 0xFFFF0000) | v;
      if (i == 3) g_rawHall = (g_rawHall & 0x0000FFFF) | ((uint32_t)v << 16);
    } else {
      ok = false;
      break;   // на зависшей шине каждое обращение ждёт 50 мс: остальные прочтём в следующий раз
    }
  }
  if (ok) g_i2cFails = 0;
  else {
    if (!g_i2cFails) g_i2cFailSince = millis();
    if (g_i2cFails < 65000) g_i2cFails++;
  }
  return ok;
}

// Биты модулей -> биты этажей (бит 0 = 1-й этаж).
static uint32_t byFloor(uint32_t raw) {
  uint32_t r = 0;
  for (int f = 0; f < MAX_FLOORS; f++) if ((raw >> FLOOR_BIT[f]) & 1) r |= 1UL << f;
  return r;
}
static uint32_t buttonsPressed() { return byFloor(~g_rawBtn); }
static uint32_t hallsPresent(bool invert) { return byFloor(invert ? g_rawHall : ~g_rawHall); }

static int32_t encoder() { return g_enc; }

// Мощность -100..100 %. 0 с торможением (оба входа высокие) удерживает кабину.
static void motorDrive(float pct) {
  if (pct > 100) pct = 100;
  if (pct < -100) pct = -100;
  // Медленный спад: ведущий вход всегда 1, на втором входе ШИМ с обратной скважностью. В паузах оба входа
  // в 1 = торможение, и напряжение на моторе равно D * Vпит. (ШИМ на IN1 при IN2 = 0 даёт быстрый спад:
  // в паузах мотор отпускается, и среднее напряжение (2D-1)*V, при D < 50 % мотор вообще не трогается.)
  uint32_t d = (uint32_t)(fabsf(pct) * 10.23f);
  if (pct > 0) { ledcWrite(PIN_MOT_IN1, 1023); ledcWrite(PIN_MOT_IN2, 1023 - d); }
  else if (pct < 0) { ledcWrite(PIN_MOT_IN2, 1023); ledcWrite(PIN_MOT_IN1, 1023 - d); }
  else { ledcWrite(PIN_MOT_IN1, 1023); ledcWrite(PIN_MOT_IN2, 1023); }
}
static void motorBrake() { motorDrive(0); }
static void motorCoast() { ledcWrite(PIN_MOT_IN1, 0); ledcWrite(PIN_MOT_IN2, 0); }

// Связи с расширителями нет дольше 0,25 с (по времени: опрос длится от 1 до 50 мс). Одиночный сбой не считается.
static bool busLost() { return g_i2cFails >= 3 && millis() - g_i2cFailSince >= 250; }

static bool estop() {
#if HAVE_ESTOP
  return digitalRead(PIN_ESTOP) == LOW;
#else
  return false;
#endif
}

static void setPixel(int i, uint8_t r, uint8_t g, uint8_t b) { g_strip.setPixelColor(i, r, g, b); }
// Вызывать до setPixel: иначе библиотека пересчитает уже записанные цвета с потерями.
static void setBrightness(uint8_t pct) { g_strip.setBrightness((uint16_t)pct * 255 / 100); }
static void showPixels() { g_strip.show(); }

}  // namespace HW
