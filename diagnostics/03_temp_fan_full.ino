/* ==========================================================================
 * 03_temp_fan_full.ino  ——  第三步：温度 + PWM 软启动 + 转速测量 + JSON 上报
 * --------------------------------------------------------------------------
 * 板子：ESP32-S3-DevKitC-1，Arduino-ESP32 3.x（2.x 也兼容，见 pwmInit）
 *
 * 接线（四线风扇，推荐）：
 *   DHT11   VDD->3V3   DATA->GPIO4(4.7k~10k 上拉到 3V3)   GND->GND
 *   风扇黑线 GND      黄线 12V+（独立电源）
 *   风扇绿线 TACH -> GPIO6，10k 上拉到 3V3（开漏输出，必须上拉）
 *   风扇蓝线 PWM  -> GPIO5
 *   LED     GPIO7 -> 330Ω -> LED -> GND（可选，指示灯）
 *   !! 12V 电源的 GND 必须和 ESP32 的 GND 连在一起，否则 PWM 不识别
 *
 * 接线（两线风扇 + MOSFET）：
 *   12V+ -> 风扇+；风扇- -> AO3400 漏极 D；源极 S -> GND
 *   栅极 G 经 100Ω 接 GPIO5，G 与 GND 之间 10k 下拉
 *   风扇两端反并联 SS34（阴极接 12V+）
 *   把下面 FAN_4WIRE 改成 0（PWM 降到 100Hz，避免啸叫）
 *
 * 无硬件时把 MOCK 改成 1：温度自动按 25→33→27 循环，转速跟着占空比走。
 *
 * 预期完整一轮日志：
 *   [CTRL] T=32.4C thr_on=32.0 -> START duty=255
 *   [CTRL] soft_start done -> ON duty=160
 *   {"ts":21500,...,"temperature_c":33.0,"fan_on":1,"fan_rpm":2380,"fan_state":"ON"}
 *   [CTRL] T=27.9C thr_off=28.0 run=21000ms -> OFF
 * ========================================================================== */

#include <DHT.h>

// ===================== 可调参数 =====================
#define MOCK            0        // 1=无硬件回放，0=接实物
#define FAN_4WIRE       1        // 1=四线风扇，0=两线风扇+MOSFET

#define DHT_PIN         4
#define FAN_PWM_PIN     5
#define FAN_TACH_PIN    6
#define LED_PIN         7

#define TEMP_INVALID    (-999.0f)
#define FAN_ON_C        32.0f
#define FAN_OFF_C       28.0f
#define MIN_RUN_MS      5000
#define MIN_OFF_MS      5000
#define SOFT_START_MS   1000
#define DUTY_RUN        160      // 0~255，约 63%
#define PPR             2        // 每转脉冲数，多数四线风扇为 2
#define STALL_RPM       300
#define STALL_MS        2000

#if FAN_4WIRE
  #define PWM_FREQ 25000
#else
  #define PWM_FREQ 100
#endif
#define PWM_RES 8

// ===================== 全局状态 =====================
DHT dht(DHT_PIN, DHT11);

enum FanState { ST_OFF, ST_START, ST_ON, ST_FAULT };
FanState state = ST_OFF;

uint32_t tState = 0, tOn = 0, tTemp = 0, tTach = 0, tPub = 0, tStall = 0, tPrint = 0;
float    tempC = TEMP_INVALID;
uint16_t rpm   = 0;
bool     sensorFault = false;
uint8_t  stallRetry  = 0;

volatile uint32_t pulseCnt = 0;
uint16_t rpmHist[3] = {0, 0, 0};
uint8_t  rpmIdx = 0;

void IRAM_ATTR onTachPulse() { pulseCnt++; }

// ===================== PWM =====================
void pwmInit() {
#if ESP_ARDUINO_VERSION_MAJOR >= 3
  ledcAttach(FAN_PWM_PIN, PWM_FREQ, PWM_RES);
#else
  ledcSetup(0, PWM_FREQ, PWM_RES);
  ledcAttachPin(FAN_PWM_PIN, 0);
#endif
}

void pwmWrite(uint8_t duty) {
#if ESP_ARDUINO_VERSION_MAJOR >= 3
  ledcWrite(FAN_PWM_PIN, duty);
#else
  ledcWrite(0, duty);
#endif
}

// ===================== 采集 =====================
float readTemp() {
#if MOCK
  uint32_t s = (millis() / 1000) % 60;
  if (s < 20)  return 25.0f + s * 0.4f;        // 25 -> 32.6
  if (s < 40)  return 33.0f + (s - 20) * 0.05f; // 33 -> 34
  return 34.5f - (s - 40) * 0.375f;             // 34.5 -> 27
#else
  float t = dht.readTemperature();
  if (isnan(t)) return TEMP_INVALID;
  return t;
#endif
}

uint16_t median3() {
  uint16_t a = rpmHist[0], b = rpmHist[1], c = rpmHist[2], t;
  if (a > b) { t = a; a = b; b = t; }
  if (b > c) { t = b; b = c; c = t; }
  if (a > b) { t = a; a = b; b = t; }
  return b;
}

void sampleRpm() {
#if MOCK
  uint8_t d = (state == ST_START) ? 255 : (state == ST_ON ? DUTY_RUN : 0);
  uint32_t r = (d == 0) ? 0 : (1900u + d * 5u + (millis() % 11) * 4u);
#else
  noInterrupts();
  uint32_t p = pulseCnt;
  pulseCnt = 0;
  interrupts();
  uint32_t r = (uint32_t)(p * 60.0f / PPR);   // 1 秒窗口
#endif
  if (r > 6000) r = 6000;
  rpmHist[rpmIdx] = (uint16_t)r;
  rpmIdx = (rpmIdx + 1) % 3;
  rpm = median3();
}

// ===================== 状态机 =====================
const char* stateName() {
  switch (state) {
    case ST_OFF:   return "OFF";
    case ST_START: return "START";
    case ST_ON:    return "ON";
    default:       return "FAULT";
  }
}

void enterFault(uint32_t now, bool isSensor) {
  state = ST_FAULT;
  tState = now;
  sensorFault = isSensor;
  Serial.printf("[FAULT] %s\n", isSensor ? "SENSOR" : "STALL");
}

void control(uint32_t now) {
  switch (state) {
    case ST_OFF:
      pwmWrite(0);
      digitalWrite(LED_PIN, LOW);
      if (tempC == TEMP_INVALID) { enterFault(now, true); break; }
      if (tempC >= FAN_ON_C && now - tState >= MIN_OFF_MS) {
        state = ST_START; tState = now;
        pwmWrite(255);                       // 软启动：先全速
        Serial.printf("[CTRL] T=%.1fC thr_on=%.1f -> START duty=255\n", tempC, FAN_ON_C);
      }
      break;

    case ST_START:
      if (now - tState >= SOFT_START_MS) {
        state = ST_ON; tState = now; tOn = now;
        pwmWrite(DUTY_RUN);
        digitalWrite(LED_PIN, HIGH);
        Serial.printf("[CTRL] soft_start done -> ON duty=%d\n", DUTY_RUN);
      }
      break;

    case ST_ON:
      if (tempC == TEMP_INVALID) { enterFault(now, true); break; }

      if (rpm < STALL_RPM) { if (tStall == 0) tStall = now; }
      else                 { tStall = 0; }
      if (tStall && now - tStall >= STALL_MS) { tStall = 0; enterFault(now, false); break; }

      if (tempC <= FAN_OFF_C && now - tOn >= MIN_RUN_MS) {
        state = ST_OFF; tState = now;
        stallRetry = 0;
        pwmWrite(0);
        digitalWrite(LED_PIN, LOW);
        Serial.printf("[CTRL] T=%.1fC thr_off=%.1f run=%lums -> OFF\n",
                      tempC, FAN_OFF_C, (unsigned long)(now - tOn));
      }
      break;

    case ST_FAULT:
      if (sensorFault) {
        pwmWrite(255);                       // 失效安全：读不到就转着
        digitalWrite(LED_PIN, HIGH);
        if (tempC != TEMP_INVALID) {
          state = ST_OFF; tState = now;
          Serial.println("[CTRL] sensor recovered -> OFF");
        }
      } else {
        pwmWrite(0);
        digitalWrite(LED_PIN, ((now / 300) % 2) ? HIGH : LOW);
        if (now - tState >= 2000 && stallRetry < 1) {
          stallRetry = 1;
          state = ST_START; tState = now;
          pwmWrite(255);
          Serial.println("[CTRL] retry after stall");
        }
      }
      break;
  }
}

// ===================== 上报 =====================
void publish() {
  uint8_t fanOn = (state == ST_ON || state == ST_START) ? 1 : 0;
  Serial.printf("{\"ts\":%lu,\"temperature_c\":%.1f,\"fan_on\":%u,\"fan_rpm\":%u,\"fan_state\":\"%s\"}\n",
                (unsigned long)millis(), tempC, fanOn, rpm, stateName());
}

// ===================== 主程序 =====================
void setup() {
  Serial.begin(115200);
  delay(300);
  pinMode(LED_PIN, OUTPUT);
  digitalWrite(LED_PIN, LOW);

  pwmInit();
  attachInterrupt(digitalPinToInterrupt(FAN_TACH_PIN), onTachPulse, RISING);
  dht.begin();
  delay(1500);

  tState = tTemp = tTach = tPub = millis();
  Serial.println("\n[boot] 03_temp_fan_full");
  Serial.printf("[cfg] on=%.1fC off=%.1fC duty=%d ppr=%d mock=%d\n",
                FAN_ON_C, FAN_OFF_C, DUTY_RUN, PPR, MOCK);
}

void loop() {
  uint32_t now = millis();

  if (now - tTemp >= 2000) { tTemp = now; tempC = readTemp(); }
  if (now - tTach >= 1000) { tTach = now; sampleRpm(); }

  control(now);

  if (now - tPub >= 1000) { tPub = now; publish(); }
}
