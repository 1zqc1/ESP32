/* ==========================================================================
 * 02_temp_fan_led.ino  ——  第二步：回差状态机 + 板载灯模拟风扇启停
 * --------------------------------------------------------------------------
 * 这一版同时支持两种灯，改一个宏就能切：
 *   LED_KIND = 0  外接普通 LED（GPIO 直接推，串 330Ω）
 *   LED_KIND = 1  板载 WS2812 彩色灯珠（S3-DevKitC-1 自带那颗）
 *
 * 板载灯的关键：它是 WS2812，不是普通 LED。
 *   - 只用 digitalWrite(pin, HIGH) 点不亮，必须按时序发数据
 *   - Arduino-ESP32 核心自带 neopixelWrite(pin, R, G, B)，一行搞定
 *   - 引脚：DevKitC-1 v1.0 是 GPIO48，v1.1 改成 GPIO38。
 *     先烧 48，不亮就把 LED_PIN 改 38，再烧一次，哪个亮就是哪个
 *
 * 颜色约定（板载灯模式）：
 *   灭 = 风扇停    绿 = 风扇运行    红 = 故障（传感器读不到）
 *
 * 三条规则：
 *   1. 28 ℃ 开、24 ℃ 关（按你当前室温改的，环境热就往上调）
 *   2. 开起来至少跑 5 秒，关了至少停 5 秒
 *   3. 读不到温度就强制开（失效安全），并报 FAULT
 *
 * 预期输出（事件发生时才打印，便于核对）：
 *   [CTRL] T=28.4C thr_on=28.0 -> ON
 *   [CTRL] T=23.8C thr_off=24.0 run=12800ms -> OFF
 *   [TEMP] T=30.1C fan_on=1
 * ========================================================================== */

#include <DHT.h>

// ================= 灯的选择 =================
#define LED_KIND     1        // 0=外接普通 LED, 1=板载 WS2812
#define LED_PIN      48       // 板载灯先试 48，不亮改 38；外接灯填你接的脚
#define LED_BRIGHT   24       // 板载灯亮度 0~255，24 够看，别开太亮

// ================= 温控参数 =================
#define DHT_PIN       4
#define DHT_TYPE      DHT11

#define TEMP_INVALID  (-999.0f)
// 阈值按"静止读数"定：开 = 静止 + 1.5，关 = 静止 + 0.6，回差约 1 ℃。
// 你实测静止 26.5 左右，所以是 28.0 / 27.3。
// 如果串口里静止值不是 26.5，这两个数要跟着改，规则不变。
#define FAN_ON_C      28.0f
#define FAN_OFF_C     27.3f
#define MIN_RUN_MS    5000
#define MIN_OFF_MS    5000

DHT dht(DHT_PIN, DHT_TYPE);

enum FanState { ST_OFF, ST_ON, ST_FAULT };
FanState state = ST_OFF;

uint32_t tState = 0;      // 进入当前状态的时间
uint32_t tOn    = 0;      // 本次开机的时刻
uint32_t tTemp  = 0;
float    tempC  = TEMP_INVALID;

// 0=灭 1=绿 2=红
void ledSet(uint8_t mode) {
  static uint8_t last = 255;               // 记住上次状态，避免每圈重发数据
  if (mode == last) return;
  last = mode;

#if LED_KIND
  if (mode == 0)      neopixelWrite(LED_PIN, 0, 0, 0);
  else if (mode == 1) neopixelWrite(LED_PIN, 0, LED_BRIGHT, 0);       // 绿
  else                neopixelWrite(LED_PIN, LED_BRIGHT, 0, 0);       // 红
#else
  digitalWrite(LED_PIN, (mode == 0) ? LOW : HIGH);
#endif
}

float readTemp() {
  float t = dht.readTemperature();
  if (isnan(t)) return TEMP_INVALID;
  return t;
}

void setup() {
  Serial.begin(115200);
  delay(300);

#if LED_KIND == 0
  pinMode(LED_PIN, OUTPUT);
  digitalWrite(LED_PIN, LOW);
#endif
  ledSet(0);

  dht.begin();
  delay(1500);

  tState = millis();
  Serial.println("\n[boot] 02_temp_fan_led");
  Serial.printf("[cfg] on=%.1fC off=%.1fC led_kind=%d pin=%d\n",
                FAN_ON_C, FAN_OFF_C, LED_KIND, LED_PIN);
}

void loop() {
  uint32_t now = millis();

  if (now - tTemp >= 2000) {
    tTemp = now;
    tempC = readTemp();
  }

  switch (state) {
    case ST_OFF:
      ledSet(0);
      if (tempC == TEMP_INVALID) {
        state = ST_FAULT; tState = now;
        Serial.println("[FAULT] sensor invalid -> fail-safe ON");
        break;
      }
      if (tempC >= FAN_ON_C && now - tState >= MIN_OFF_MS) {
        state = ST_ON; tState = now; tOn = now;
        ledSet(1);
        Serial.printf("[CTRL] T=%.1fC thr_on=%.1f -> ON\n", tempC, FAN_ON_C);
      }
      break;

    case ST_ON:
      ledSet(1);
      if (tempC == TEMP_INVALID) {
        state = ST_FAULT; tState = now;
        Serial.println("[FAULT] sensor invalid -> fail-safe ON");
        break;
      }
      if (tempC <= FAN_OFF_C && now - tOn >= MIN_RUN_MS) {
        state = ST_OFF; tState = now;
        ledSet(0);
        Serial.printf("[CTRL] T=%.1fC thr_off=%.1f run=%lums -> OFF\n",
                      tempC, FAN_OFF_C, (unsigned long)(now - tOn));
      }
      break;

    case ST_FAULT:
      ledSet(2);                        // 红灯：故障，同时保持失效安全
      if (tempC != TEMP_INVALID) {
        state = ST_OFF; tState = now;
        Serial.println("[CTRL] sensor recovered -> OFF");
      }
      break;
  }

  static uint32_t tPrint = 0;
  if (now - tPrint >= 2000) {
    tPrint = now;
    Serial.printf("[TEMP] T=%.1fC fan_on=%d\n", tempC, (state == ST_ON) ? 1 : 0);
  }
}
