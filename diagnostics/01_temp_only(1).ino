/* ==========================================================================
 * 01_temp_only.ino  ——  第一步：只读 DHT11，串口打印
 * --------------------------------------------------------------------------
 * 接线（裸 DHT11 四针 / 三针模块都适用）：
 *   1 脚 VDD  -> 3V3
 *   2 脚 DATA -> GPIO4，并用 4.7k~10k 上拉到 3V3（三针模块板上已带，不用再加）
 *   3 脚 NC   -> 悬空
 *   4 脚 GND  -> GND
 *
 * 板子：ESP32-S3-DevKitC-1
 * 工具菜单：USB CDC On Boot = Enabled（不开的话串口是空的）
 *
 * 预期输出（每 2 秒一行）：
 *   [TEMP] t=12480ms T=27.4C RH=48% ok=1
 *   读失败时：T=-999.0C RH=-1% ok=0
 * ========================================================================== */

#include <DHT.h>

#define DHT_PIN       4
#define DHT_TYPE      DHT11
#define TEMP_INVALID  (-999.0f)

DHT dht(DHT_PIN, DHT_TYPE);
uint32_t t0 = 0;

void setup() {
  Serial.begin(115200);
  delay(300);
  Serial.println("\n[boot] 01_temp_only");
  dht.begin();
  delay(1500);            // DHT11 上电后需要约 1s 稳定
  t0 = millis();
}

void loop() {
  float t = dht.readTemperature();
  float h = dht.readHumidity();
  bool ok = !isnan(t) && !isnan(h);

  Serial.printf("[TEMP] t=%lums T=%.1fC RH=%.0f%% ok=%d\n",
                (unsigned long)(millis() - t0),
                ok ? t : TEMP_INVALID,
                ok ? h : -1.0f,
                ok ? 1 : 0);

  delay(2000);            // 采样间隔不小于 1s，建议 2s
}
