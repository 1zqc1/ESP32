/* ==========================================================================
 * 04_dht_diag.ino  ——  读不到温度时用这个定位问题
 * --------------------------------------------------------------------------
 * 适用现象：串口一直打印 T=-999.0C ok=0（boot 正常，说明板子和串口没问题）
 *
 * 它会做两件事：
 *   1. 对每个可用引脚发一次 DHT 起始信号（拉低 18ms 再释放），数 6ms 内的电平跳变
 *      - 正常 DHT11/DHT22 会回 80us 低 + 80us 高 + 40 位数据，跳变数在 80 上下
 *      - 跳变 0        -> 这个脚上没有器件，或器件没上电
 *      - idle 一直 0   -> 这个脚被短路到 GND，或线接反
 *   2. 打印每个脚的静止电平，方便判断“悬空”还是“被拉低”
 *
 * 用法：烧进去，打开串口（115200），看哪一行是 DHT responding，
 *       那个脚就是模块实际插的脚，把它填回 01/02/03 里的 DHT_PIN。
 *
 * 注意：扫描会短暂拉低一些引脚，属于安全操作；已避开 USB(19/20)、
 *       串口(43/44)、启动脚(0/3/45/46) 和 PSRAM(33~37)。
 * ========================================================================== */

static const uint8_t PINS[] = {
  1, 2, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13,
  14, 15, 16, 17, 18, 21, 38, 39, 40, 41, 42, 47, 48
};

int countEdges(uint8_t pin, uint32_t windowUs) {
  pinMode(pin, OUTPUT);
  digitalWrite(pin, LOW);
  delayMicroseconds(18000);          // 主机起始信号：拉低至少 18ms
  pinMode(pin, INPUT_PULLUP);        // 释放总线，等器件回应

  uint32_t t0 = micros();
  int last  = digitalRead(pin);
  int edges = 0;
  while (micros() - t0 < windowUs) {
    int v = digitalRead(pin);
    if (v != last) { edges++; last = v; }
  }
  return edges;
}

void setup() {
  Serial.begin(115200);
  delay(500);
  Serial.println("\n[diag] DHT bus scan");
  Serial.println("pin | idle | edges | verdict");
  Serial.println("----+------+-------+---------------------------");

  for (unsigned i = 0; i < sizeof(PINS); i++) {
    uint8_t p = PINS[i];
    pinMode(p, INPUT_PULLUP);
    delay(2);
    int idle = digitalRead(p);
    int e = countEdges(p, 6000);

    const char *v = "no device";
    if (idle == 0 && e < 5)      v = "stuck LOW: short / swapped";
    else if (e >= 20)            v = "DHT responding";
    else if (e > 0)              v = "noise only";

    Serial.printf("%3u |  %d   |  %3d  | %s\n", p, idle, e, v);
  }

  Serial.println("----+------+-------+---------------------------");
  Serial.println("[diag] 有 'DHT responding' 的那一行就是实际接的脚");
  Serial.println("[diag] 全部 0 跳变 = 模块没上电 / 没上拉 / 线断");
  Serial.println("[done]");
}

void loop() {
  delay(2000);
}
