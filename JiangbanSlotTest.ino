#include <Arduino.h>
#include <DHT.h>
#include <PubSubClient.h>
#include <Preferences.h>
#include <U8x8lib.h>
#include <WiFi.h>
#include <Wire.h>
#include "VoiceFanProtocol.h"
#include <esp_arduino_version.h>
#include <math.h>
#if __has_include(<driver/pulse_cnt.h>)
#include <driver/pulse_cnt.h>
#endif

#if __has_include("secrets.h")
#include "secrets.h"
#else
#include "secrets.example.h"
#endif

constexpr uint8_t SWITCH_PIN = 4;
constexpr uint8_t HX_DATA_PIN = 5;
constexpr uint8_t HX_CLOCK_PIN = 6;
constexpr uint8_t OLED_SDA = 8;
constexpr uint8_t OLED_SCL = 9;
constexpr uint8_t DHT_PIN = 11;
constexpr uint8_t FAN_TACH_PIN = 7;
constexpr uint8_t FAN_PWM_PIN = 10;
constexpr uint8_t FAN_PWM_CHANNEL = 0;
constexpr uint8_t VOICE_RX_PIN = 18;
constexpr uint8_t VOICE_TX_PIN = 17;
constexpr uint32_t VOICE_BAUD = 115200;
constexpr uint8_t FAN_PULSES_PER_REV = 2;
constexpr float FAN_ON_C = 28.0f;
constexpr float FAN_OFF_C = 27.3f;
constexpr uint32_t FAN_MIN_STATE_MS = 5000;
constexpr char MQTT_TOPIC[] = "jiangban/bench01/telemetry";
constexpr uint8_t SAMPLE_COUNT = 8;
constexpr uint32_t SETTLE_MS = 400;
constexpr uint32_t SAMPLE_TIMEOUT_MS = 1500;

U8X8_SSD1306_128X64_NONAME_HW_I2C oled(U8X8_PIN_NONE, OLED_SCL, OLED_SDA);
portMUX_TYPE hxClockLock = portMUX_INITIALIZER_UNLOCKED;
bool hasOled = false;
bool switchReading = false;
bool inserted = false;
uint32_t switchChangedAt = 0;
uint32_t settleSince = 0;
uint32_t lastSampleAt = 0;
uint32_t lastReportAt = 0;
bool hxFault = false;

int32_t samples[SAMPLE_COUNT] = {};
uint8_t sampleIndex = 0;
uint8_t sampleCount = 0;
int64_t sampleSum = 0;
double zero = 0;
double countsPerGram = 0;
bool tared = false;
bool rangeSet = false;
float minGrams = 0;
float maxGrams = 0;

char command[48];
size_t commandLength = 0;
bool commandTooLong = false;

DHT tempSensor(DHT_PIN, DHT11);
uint32_t lastTachCount = 0;
bool tachReady = false;
float temperatureC = NAN;
bool fanRequestedOn = true;
uint8_t fanDutyPercent = 100;
int manualFanPercent = -1;
bool fanPwmReady = false;
uint32_t lastTemperatureAt = 0;
uint32_t fanChangedAt = 0;
uint32_t lastTachAt = 0;
uint32_t fanRpm = 0;
bool haveRpm = false;

struct Telemetry {
  char json[384];
};

QueueHandle_t telemetryQueue = nullptr;
uint32_t lastTelemetryAt = 0;

#if __has_include(<driver/pulse_cnt.h>)
pcnt_unit_handle_t tachUnit = nullptr;

bool startTach() {
  pcnt_unit_config_t unit{};
  unit.low_limit = -30000;
  unit.high_limit = 30000;
  unit.flags.accum_count = 1;
  pcnt_chan_config_t input{};
  input.edge_gpio_num = FAN_TACH_PIN;
  input.level_gpio_num = -1;
  pcnt_channel_handle_t channel = nullptr;
  pcnt_glitch_filter_config_t filter{};
  filter.max_glitch_ns = 5000;
  return pcnt_new_unit(&unit, &tachUnit) == ESP_OK &&
         pcnt_new_channel(tachUnit, &input, &channel) == ESP_OK &&
         pcnt_channel_set_edge_action(channel, PCNT_CHANNEL_EDGE_ACTION_HOLD,
                                      PCNT_CHANNEL_EDGE_ACTION_INCREASE) == ESP_OK &&
         pcnt_unit_set_glitch_filter(tachUnit, &filter) == ESP_OK &&
         pcnt_unit_add_watch_point(tachUnit, unit.high_limit) == ESP_OK &&
         pcnt_unit_enable(tachUnit) == ESP_OK &&
         pcnt_unit_clear_count(tachUnit) == ESP_OK && pcnt_unit_start(tachUnit) == ESP_OK;
}

uint32_t tachCount() {
  int count = 0;
  if (tachReady) pcnt_unit_get_count(tachUnit, &count);
  return static_cast<uint32_t>(count);
}
#else
portMUX_TYPE tachLock = portMUX_INITIALIZER_UNLOCKED;
volatile uint32_t tachPulses = 0;
void IRAM_ATTR countTachPulse() {
  portENTER_CRITICAL_ISR(&tachLock);
  ++tachPulses;
  portEXIT_CRITICAL_ISR(&tachLock);
}

bool startTach() {
  attachInterrupt(digitalPinToInterrupt(FAN_TACH_PIN), countTachPulse, FALLING);
  return true;
}

uint32_t tachCount() {
  portENTER_CRITICAL(&tachLock);
  const uint32_t count = tachPulses;
  portEXIT_CRITICAL(&tachLock);
  return count;
}
#endif

void setFanDuty(uint8_t percent, uint32_t now) {
  if (fanRequestedOn != (percent > 0)) fanChangedAt = now;
  fanRequestedOn = percent > 0;
  fanDutyPercent = percent;
  if (!fanPwmReady) return;
  // TXS0108E channel A6 -> B6 is non-inverting.
  const uint32_t duty = (percent * 255u + 50u) / 100u;
#if ESP_ARDUINO_VERSION_MAJOR >= 3
  ledcWrite(FAN_PWM_PIN, duty);
#else
  ledcWrite(FAN_PWM_CHANNEL, duty);
#endif
}

void applyFanControl(uint32_t now) {
  if (!isfinite(temperatureC)) {
    setFanDuty(100, now);
  } else if (manualFanPercent >= 0) {
    setFanDuty(manualFanPercent, now);
  } else if (now - fanChangedAt >= FAN_MIN_STATE_MS) {
    if (temperatureC >= FAN_ON_C) setFanDuty(100, now);
    else if (temperatureC <= FAN_OFF_C) setFanDuty(0, now);
    else setFanDuty(fanRequestedOn ? 100 : 0, now);
  }
}

void updateFan(uint32_t now) {
  const uint32_t elapsed = now - lastTachAt;
  if (elapsed >= 2000) {
    const uint32_t count = tachCount();
    const uint32_t pulses = count - lastTachCount;
    lastTachCount = count;
    fanRpm = (static_cast<uint64_t>(pulses) * 60000) / (elapsed * FAN_PULSES_PER_REV);
    haveRpm = tachReady;
    lastTachAt = now;
  }
  if (now - lastTemperatureAt < 3000) {
    return;
  }
  lastTemperatureAt = now;
  temperatureC = tempSensor.readTemperature();
  applyFanControl(now);
}

void networkTask(void *) {
  WiFi.mode(WIFI_STA);
  WiFi.setAutoReconnect(true);
  WiFi.begin(WIFI_SSID, WIFI_PASSWORD);
  WiFiClient transport;
  PubSubClient mqtt(transport);
  mqtt.setServer(MQTT_HOST, MQTT_PORT);
  mqtt.setBufferSize(512);
  mqtt.setSocketTimeout(2);
  char clientId[32];
  snprintf(clientId, sizeof(clientId), "jiangban-%012llx",
           static_cast<unsigned long long>(ESP.getEfuseMac() & 0xffffffffffffULL));
  uint32_t mqttAttemptAt = millis() - 5000;
  bool wifiWasConnected = false;
  Telemetry packet;
  while (true) {
    const bool wifiConnected = WiFi.status() == WL_CONNECTED;
    if (wifiConnected && !wifiWasConnected) {
      Serial.printf("[WiFi] IP %s\n", WiFi.localIP().toString().c_str());
    }
    wifiWasConnected = wifiConnected;
    if (!wifiConnected) {
      if (transport.connected()) {
        transport.stop();
      }
    } else if (!mqtt.connected()) {
      const uint32_t now = millis();
      if (now - mqttAttemptAt >= 5000) {
        mqttAttemptAt = now;
        const bool connected = MQTT_USER[0]
            ? mqtt.connect(clientId, MQTT_USER, MQTT_PASSWORD)
            : mqtt.connect(clientId);
        Serial.printf("[MQTT] %s state=%d\n", connected ? "connected" : "retry", mqtt.state());
      }
    } else {
      mqtt.loop();
      if (xQueueReceive(telemetryQueue, &packet, 0) == pdTRUE) {
        if (!mqtt.publish(MQTT_TOPIC, packet.json)) {
          Serial.println("[MQTT] publish failed");
          transport.stop();
        }
      }
    }
    vTaskDelay(pdMS_TO_TICKS(20));
  }
}

void queueTelemetry(bool hasGrams, double grams, const char *status) {
  const uint32_t now = millis();
  if (telemetryQueue == nullptr || now - lastTelemetryAt < 2000) {
    return;
  }
  lastTelemetryAt = now;
  char weight[32] = "null";
  char temp[24] = "null";
  char rpm[16] = "null";
  const bool tempValid = isfinite(temperatureC);
  if (hasGrams && isfinite(grams)) {
    snprintf(weight, sizeof(weight), "%.2f", grams);
  }
  if (tempValid) {
    snprintf(temp, sizeof(temp), "%.1f", temperatureC);
  }
  if (haveRpm) {
    snprintf(rpm, sizeof(rpm), "%lu", static_cast<unsigned long>(fanRpm));
  }
  Telemetry packet;
  const int length = snprintf(
      packet.json, sizeof(packet.json),
      "{\n"
      "  \"device_id\": \"bench01\",\n"
      "  \"slot_id\": 1,\n"
      "  \"inserted\": %s,\n"
      "  \"weight_g\": %s,\n"
      "  \"status\": \"%s\",\n"
      "  \"temperature_c\": %s,\n"
      "  \"temperature_valid\": %s,\n"
      "  \"fan_requested_on\": %s,\n"
      "  \"fan_rpm\": %s,\n"
      "  \"fan_pwm_ready\": %s,\n"
      "  \"uptime_ms\": %lu\n"
      "}",
      inserted ? "true" : "false", weight, status, temp, tempValid ? "true" : "false",
      fanRequestedOn ? "true" : "false", rpm, fanPwmReady ? "true" : "false",
      static_cast<unsigned long>(now));
  if (length > 0 && static_cast<size_t>(length) < sizeof(packet.json)) {
    xQueueOverwrite(telemetryQueue, &packet);
  }
}

void clearSamples() {
  sampleIndex = 0;
  sampleCount = 0;
  sampleSum = 0;
}

bool samplesReady() {
  return !hxFault && sampleCount == SAMPLE_COUNT;
}

double averageRaw() {
  return static_cast<double>(sampleSum) / SAMPLE_COUNT;
}

void updateSwitch(uint32_t now) {
  const bool pressed = digitalRead(SWITCH_PIN) == LOW;
  if (pressed != switchReading) {
    switchReading = pressed;
    switchChangedAt = now;
  }
  if (inserted != switchReading && now - switchChangedAt >= 30) {
    inserted = switchReading;
    settleSince = now;
    clearSamples();
  }
}

int32_t readHx711() {
  uint32_t bits = 0;
  // Prevent interruption while SCK is high, which could power down the HX711.
  portENTER_CRITICAL(&hxClockLock);
  for (int i = 0; i < 24; ++i) {
    digitalWrite(HX_CLOCK_PIN, HIGH);
    delayMicroseconds(1);
    bits = (bits << 1) | digitalRead(HX_DATA_PIN);
    digitalWrite(HX_CLOCK_PIN, LOW);
    delayMicroseconds(1);
  }
  // Pulse 25 selects channel A, gain 128 for the next conversion.
  digitalWrite(HX_CLOCK_PIN, HIGH);
  delayMicroseconds(1);
  digitalWrite(HX_CLOCK_PIN, LOW);
  portEXIT_CRITICAL(&hxClockLock);
  const int32_t value = static_cast<int32_t>(bits);
  return bits & 0x800000 ? value - 0x1000000 : value;
}

void updateScale(uint32_t now) {
  if (digitalRead(HX_DATA_PIN) != LOW) {
    if (now - lastSampleAt >= SAMPLE_TIMEOUT_MS) {
      hxFault = true;
      clearSamples();
    }
    return;
  }
  delayMicroseconds(1);
  const int32_t value = readHx711();
  lastSampleAt = now;
  hxFault = value == -8388608 || value == 8388607;
  if (hxFault) {
    clearSamples();
    return;
  }
  if (now - settleSince < SETTLE_MS) {
    return;
  }
  if (sampleCount == SAMPLE_COUNT) {
    sampleSum -= samples[sampleIndex];
  } else {
    ++sampleCount;
  }
  samples[sampleIndex] = value;
  sampleSum += value;
  sampleIndex = (sampleIndex + 1) % SAMPLE_COUNT;
}

struct ScaleCalibration {
  double offset;
  double factor;  // Zero until calibrated with a reference weight.
};

Preferences scaleStore;
bool scaleStoreReady = false;

void applyScaleCalibration(const ScaleCalibration &value) {
  zero = value.offset;
  countsPerGram = value.factor;
  tared = true;
}

bool saveScaleCalibration(const ScaleCalibration &value) {
  if (!scaleStoreReady || scaleStore.putBytes("scale-v1", &value, sizeof(value)) != sizeof(value)) {
    Serial.println("ERR calibration: storage write failed");
    return false;
  }
  applyScaleCalibration(value);
  return true;
}

void loadScaleCalibration() {
  scaleStoreReady = scaleStore.begin("jiangban", false);
  if (!scaleStoreReady) {
    Serial.println("ERR calibration: storage unavailable");
    return;
  }
  if (!scaleStore.isKey("scale-v1")) return;
  ScaleCalibration value{};
  if (scaleStore.getBytesLength("scale-v1") != sizeof(value) ||
      scaleStore.getBytes("scale-v1", &value, sizeof(value)) != sizeof(value) ||
      !isfinite(value.offset) || fabs(value.offset) > 8388608 || !isfinite(value.factor)) {
    Serial.println("ERR calibration: invalid saved data");
    return;
  }
  applyScaleCalibration(value);
  Serial.printf("Loaded calibration: zero=%.3f counts/g=%.3f\n", zero, countsPerGram);
}

void diagnoseTach() {
  unsigned highSamples = 0;
  unsigned samples = 0;
  unsigned falling = 0;
  bool previous = digitalRead(FAN_TACH_PIN);
  const uint32_t initialPulses = tachCount();
  const uint32_t start = micros();
  while (micros() - start < 250000) {
    const bool high = digitalRead(FAN_TACH_PIN);
    highSamples += high;
    ++samples;
    if (previous && !high) ++falling;
    previous = high;
    delayMicroseconds(10);
  }
  const uint32_t elapsed = micros() - start;
  const uint32_t counted = tachCount() - initialPulses;
  Serial.printf("[TACH_DIAG] pin=%u us=%lu high=%u low=%u falling=%u counted=%lu ready=%d\n",
                FAN_TACH_PIN, static_cast<unsigned long>(elapsed), highSamples,
                samples - highSamples, falling, static_cast<unsigned long>(counted), tachReady);
}

void readVoiceCommands() {
  static voice_fan::Decoder decoder;
  using voice_fan::Command;
  using voice_fan::Reply;

  for (unsigned i = 0; i < 32 && Serial1.available(); ++i) {
    const int byte = Serial1.read();
    if (byte < 0) break;
    const uint32_t now = millis();
    const Command command = decoder.push(static_cast<uint8_t>(byte), now);
    if (command == Command::None) continue;

    Reply reply;
    if (command == Command::Status) {
      reply = !haveRpm ? Reply::TachUnavailable
                       : (fanRpm > 0 ? Reply::Spinning : Reply::Stopped);
    } else if (!fanPwmReady) {
      reply = Reply::PwmUnavailable;
    } else {
      switch (command) {
        case Command::Full:
          manualFanPercent = 100;
          reply = Reply::FullSet;
          break;
        case Command::Off:
          manualFanPercent = 0;
          reply = Reply::OffSet;
          break;
        case Command::Medium:
          manualFanPercent = 60;
          reply = Reply::MediumSet;
          break;
        case Command::Auto:
          manualFanPercent = -1;
          reply = Reply::AutoSet;
          break;
        default:
          continue;
      }
      applyFanControl(now);
      if (!isfinite(temperatureC) && manualFanPercent >= 0 && manualFanPercent < 100) {
        reply = Reply::TemperatureProtection;
      }
    }
    const uint8_t frame[] = {
      voice_fan::replyHeader, voice_fan::commandHeader[1], voice_fan::commandHeader[2],
      static_cast<uint8_t>(reply), voice_fan::frameEnd,
    };
    Serial1.write(frame, sizeof(frame));
    Serial.printf("[VOICE] command=%02X reply=%02X duty_pct=%u rpm=%lu\n",
                  static_cast<unsigned>(command), static_cast<unsigned>(reply),
                  fanDutyPercent, static_cast<unsigned long>(fanRpm));
  }
}

void printHelp() {
  Serial.println("Commands: tare | cal <grams> | restore <zero> <counts/g> | range <min_g> <max_g> | fan <0..100|auto> | tachdiag | help");
}

void runCommand(const char *line) {
  float first = 0;
  float second = 0;
  char extra;
  if (strncmp(line, "fan ", 4) == 0) {
    const char *arg = line + 4;
    if (!fanPwmReady) {
      Serial.println("ERR fan: PWM unavailable");
      return;
    }
    if (strcmp(arg, "auto") == 0) {
      manualFanPercent = -1;
    } else if (*arg && strlen(arg) <= 3 && strspn(arg, "0123456789") == strlen(arg) && atoi(arg) <= 100) {
      manualFanPercent = atoi(arg);
    } else {
      Serial.println("ERR fan: expected 0..100 or auto");
      return;
    }
    applyFanControl(millis());
    Serial.printf("OK fan: mode=%s duty=%u%%\n", manualFanPercent < 0 ? "auto" : "manual", fanDutyPercent);
  } else if (strcmp(line, "tachdiag") == 0) {
    diagnoseTach();
  } else if (strcmp(line, "tare") == 0) {
    if (inserted || !samplesReady()) {
      Serial.println("ERR tare: empty the slot and wait for raw readings");
      return;
    }
    if (!saveScaleCalibration({averageRaw(), countsPerGram})) return;
    Serial.println("OK tare");
  } else if (sscanf(line, "cal %f %c", &first, &extra) == 1 && isfinite(first) && first > 0) {
    if (!tared || !samplesReady()) {
      Serial.println("ERR cal: tare first and wait for a stable reference load");
      return;
    }
    const double delta = averageRaw() - zero;
    if (fabs(delta) < 100) {
      Serial.println("ERR cal: load change too small; check the reference and wiring");
      return;
    }
    if (!saveScaleCalibration({zero, delta / first})) return;
    Serial.printf("OK cal: %.3f counts/g\n", countsPerGram);
  } else if (sscanf(line, "restore %f %f %c", &first, &second, &extra) == 2 &&
             isfinite(first) && fabs(first) <= 8388608 && isfinite(second) && second != 0) {
    if (saveScaleCalibration({first, second})) Serial.println("OK restore");
  } else if (sscanf(line, "range %f %f %c", &first, &second, &extra) == 2 &&
             isfinite(first) && isfinite(second) && first >= 0 && second > first) {
    minGrams = first;
    maxGrams = second;
    rangeSet = true;
    Serial.printf("OK range: %.2f to %.2f g\n", minGrams, maxGrams);
  } else {
    printHelp();
  }
}

void readCommands() {
  while (Serial.available()) {
    const int input = Serial.read();
    if (input == '\r' || input == '\n') {
      if (commandTooLong) {
        Serial.println("ERR command too long");
      } else if (commandLength > 0) {
        command[commandLength] = '\0';
        runCommand(command);
      }
      commandLength = 0;
      commandTooLong = false;
    } else if (commandLength < sizeof(command) - 1) {
      command[commandLength++] = static_cast<char>(input);
    } else {
      commandTooLong = true;
    }
  }
}

void report() {
  const bool ready = samplesReady();
  const bool hasGrams = ready && tared && countsPerGram != 0;
  const double grams = hasGrams ? (averageRaw() - zero) / countsPerGram : 0;
  const char *status;
  if (hxFault) {
    status = "HX711_ERROR";
  } else if (!inserted) {
    status = "NOT_INSERTED";
  } else if (!ready) {
    status = "SETTLING";
  } else if (!hasGrams || !rangeSet) {
    status = "NEED_SETUP";
  } else {
    status = grams >= minGrams && grams <= maxGrams ? "PASS" : "WRONG_WEIGHT";
  }

  Serial.printf("slot=%u ", inserted ? 1u : 0u);
  if (ready) {
    Serial.printf("raw=%.0f ", averageRaw());
  } else {
    Serial.print("raw=-- ");
  }
  if (hasGrams) {
    Serial.printf("weight=%.2f g ", grams);
  } else {
    Serial.print("weight=-- ");
  }
  Serial.println(status);
  Serial.printf("[FAN] temp=%.1f valid=%d request=%d rpm=%lu pwm_ready=%d duty_pct=%u mode=%s\n",
                temperatureC, isfinite(temperatureC), fanRequestedOn,
                static_cast<unsigned long>(fanRpm), fanPwmReady, fanDutyPercent, manualFanPercent < 0 ? "auto" : "manual");
  queueTelemetry(hasGrams, grams, status);

  if (hasOled) {
    char line[17];
    snprintf(line, sizeof(line), "%-16s", status);
    oled.drawString(0, 2, line);
    if (hasGrams) {
      snprintf(line, sizeof(line), "%10.1f g    ", grams);
    } else {
      snprintf(line, sizeof(line), "%-16s", "Weight: --");
    }
    oled.drawString(0, 4, line);
  }
}

// Called every 500 ms, giving the BH1750 its full first conversion interval.
void reportLight() {
  static uint8_t sensorAddress = 0;
  if (sensorAddress == 0) {
    for (uint8_t address : {0x23, 0x5C}) {
      Wire.beginTransmission(address);
      Wire.write(0x10);  // Continuous high-resolution measurement.
      if (Wire.endTransmission() == 0) {
        sensorAddress = address;
        return;
      }
    }
  } else if (Wire.requestFrom(sensorAddress, static_cast<uint8_t>(2)) == 2) {
    const uint16_t high = Wire.read();
    const uint16_t raw = (high << 8) | Wire.read();
    Serial.printf("[LIGHT] lux=%.1f valid=1\n", raw / 1.2);
    return;
  }
  sensorAddress = 0;
  Serial.println("[LIGHT] lux=-- valid=0");
}

void setup() {
  Serial.begin(115200);
  Serial1.begin(VOICE_BAUD, SERIAL_8N1, VOICE_RX_PIN, VOICE_TX_PIN);
  loadScaleCalibration();
  pinMode(SWITCH_PIN, INPUT_PULLUP);
  pinMode(HX_DATA_PIN, INPUT_PULLUP);
  pinMode(HX_CLOCK_PIN, OUTPUT);
  digitalWrite(HX_CLOCK_PIN, LOW);

  Wire.begin(OLED_SDA, OLED_SCL);
  for (uint8_t address : {0x3C, 0x3D}) {
    Wire.beginTransmission(address);
    if (Wire.endTransmission() == 0) {
      oled.setI2CAddress(address << 1);
      oled.begin();
      oled.setFont(u8x8_font_chroma48medium8_r);
      oled.drawString(0, 0, "Jiangban");
      hasOled = true;
      break;
    }
  }

  settleSince = millis();
  lastSampleAt = settleSince;
  switchReading = digitalRead(SWITCH_PIN) == LOW;
  inserted = switchReading;
  tempSensor.begin();
  pinMode(FAN_TACH_PIN, INPUT);
  tachReady = startTach();
  if (!tachReady) Serial.println("ERR tach: counter setup failed");
  pinMode(FAN_PWM_PIN, OUTPUT);
  digitalWrite(FAN_PWM_PIN, HIGH);
#if ESP_ARDUINO_VERSION_MAJOR >= 3
  fanPwmReady = ledcAttach(FAN_PWM_PIN, 25000, 8);
#else
  fanPwmReady = ledcSetup(FAN_PWM_CHANNEL, 25000, 8) > 0;
  if (fanPwmReady) {
    ledcAttachPin(FAN_PWM_PIN, FAN_PWM_CHANNEL);
  }
#endif
  lastTachAt = millis();
  lastTemperatureAt = lastTachAt;
  fanChangedAt = lastTachAt;
  setFanDuty(100, lastTachAt);
  if (WIFI_SSID[0] && MQTT_HOST[0]) {
    telemetryQueue = xQueueCreate(1, sizeof(Telemetry));
    if (telemetryQueue &&
        xTaskCreate(networkTask, "jiangban-mqtt", 6144, nullptr, 1, nullptr) != pdPASS) {
      vQueueDelete(telemetryQueue);
      telemetryQueue = nullptr;
    }
    if (!telemetryQueue) {
      Serial.println("[MQTT] task startup failed");
    }
  } else {
    Serial.println("[MQTT] fill WIFI_SSID and MQTT_HOST in the sketch");
  }
  Serial.println("Jiangban: slot switch + HX711");
  printHelp();
}

void loop() {
  const uint32_t now = millis();
  updateSwitch(now);
  updateScale(now);
  updateFan(now);
  readCommands();
  readVoiceCommands();
  if (now - lastReportAt >= 500) {
    lastReportAt = now;
    report();
    reportLight();
  }
  delay(1);
}
