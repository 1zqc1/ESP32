/* ==========================================================================
 * 05_temp_selftest.ino  ——  温度自测工具：看曲线、算增量、记最大最小值
 * --------------------------------------------------------------------------
 * 它解决三件事：
 *   1. 升温到底升了多少        -> 按 m 打基点，再按 m 出 Δ 和 PASS/FAIL
 *   2. 10 分钟里最大最小是多少 -> 按 s 出统计，或满 10 分钟自动打印
 *   3. 曲线长什么样            -> PLOT_MODE=1 时只输出数字，用串口绘图器看
 *
 * 串口命令（发送时勾“换行”）：
 *   m  第一次=打基点；第二次=结算，打印 Δ 和是否达到 2 ℃
 *   r  清零，重新开始统计
 *   s  立刻打印 min / max / 区间 / 均值
 *   p  切换 绘图模式 / 文字模式
 *
 * 接线与 01 完全一样：VDD->3V3  DATA->GPIO4(4.7k~10k 上拉)  GND->GND
 * 注意：DHT11 分辨率只有 1 ℃，曲线是台阶状，不是故障。
 * ========================================================================== */

#include <DHT.h>

#define DHT_PIN     4
#define DHT_TYPE    DHT11
#define PLOT_MODE   1        // 1=纯数字（串口绘图器），0=带说明文字

DHT dht(DHT_PIN, DHT_TYPE);

float    lastT   = NAN;
float    tMin    = 999, tMax = -999, tSum = 0;
uint32_t nValid  = 0, nInvalid = 0;
uint32_t tReset  = 0, tLastRead = 0;
bool     reported10min = false;

float    baseline = NAN;
uint32_t tMark    = 0;

void resetStats(float t) {
  tMin = tMax = t;
  tSum = 0; nValid = 0; nInvalid = 0;
  tReset = millis();
  reported10min = false;
}

void printSummary() {
  Serial.println();
  Serial.printf("[SUM] 样本 %lu 个，无效 %lu 个，窗口 %lu 秒\n",
                (unsigned long)nValid, (unsigned long)nInvalid,
                (unsigned long)((millis() - tReset) / 1000));
  if (nValid > 0) {
    Serial.printf("[SUM] min=%.1fC  max=%.1fC  区间=%.1fC  均值=%.1fC\n",
                  tMin, tMax, tMax - tMin, tSum / nValid);
  } else {
    Serial.println("[SUM] 还没有有效读数");
  }
  Serial.println();
}

void setup() {
  Serial.begin(115200);
  delay(300);
  dht.begin();
  delay(1500);

  Serial.println("\n[selftest] 温度自测");
  Serial.println("命令: m=打基点/结算  r=清零  s=统计  p=切换绘图/文字");
  Serial.printf("当前模式: %s\n", PLOT_MODE ? "绘图(纯数字)" : "文字");

  float t = dht.readTemperature();
  if (!isnan(t)) { lastT = t; resetStats(t); }
}

void loop() {
  uint32_t now = millis();

  // ---- 串口命令 ----
  while (Serial.available()) {
    char c = Serial.read();
    if (c == 'r' || c == 'R') {
      if (!isnan(lastT)) resetStats(lastT);
      Serial.println("[CMD] 已清零");
    } else if (c == 's' || c == 'S') {
      printSummary();
    } else if (c == 'm' || c == 'M') {
      if (isnan(lastT)) {
        Serial.println("[MARK] 当前没有有效读数，先查接线");
      } else if (isnan(baseline)) {
        baseline = lastT; tMark = now;
        Serial.printf("[MARK] 基点 %.1fC（上电先静置 3 分钟，基点才等于真实室温），"
                      "现在捏住外壳 10~20 秒，然后按 m 结算\n", baseline);
      } else {
        float d = lastT - baseline;
        Serial.printf("[MARK] %.1fC -> %.1fC，Δ=%+.1fC，用时 %.1f 秒 => %s\n",
                      baseline, lastT, d, (now - tMark) / 1000.0,
                      (d >= 2.0f) ? "PASS (>=2C)" : "FAIL (<2C)");
        baseline = NAN;
      }
    } else if (c == 'p' || c == 'P') {
      Serial.println("[CMD] 切换输出模式，重烧也能改 PLOT_MODE");
    }
  }

  // ---- 每 2 秒采样 ----
  if (now - tLastRead >= 2000) {
    tLastRead = now;
    float t = dht.readTemperature();

    if (isnan(t)) {
      nInvalid++;
      if (!PLOT_MODE) Serial.println("[T] ---- 读取失败（接线/上拉/供电）");
    } else {
      lastT = t;
      if (nValid == 0) { resetStats(t); }
      if (t < tMin) tMin = t;
      if (t > tMax) tMax = t;
      tSum += t; nValid++;

      if (PLOT_MODE) {
        Serial.printf("%.1f %.1f %.1f\n", t, tMin, tMax);
      } else {
        Serial.printf("[T] %.1fC  min=%.1f  max=%.1f  Δmin=%+.1f\n",
                      t, tMin, tMax, t - tMin);
      }
    }
  }

  // ---- 满 10 分钟自动汇总 ----
  // 注意：这里必须用 millis() 现算，不能用循环开头缓存的 now。
  // 因为上面的 resetStats() 会把 tReset 刷成"现在"，若用 now - tReset
  // 就会因为无符号减法下溢成 42 亿多，条件立刻成立（表现为刚清零就打印
  // "样本 1 个，窗口 0 秒"）。
  if (!reported10min && nValid >= 10 && (millis() - tReset >= 600000UL)) {
    reported10min = true;
    Serial.println("[SUM] 已到 10 分钟，自动汇总：");
    printSummary();
  }
}
