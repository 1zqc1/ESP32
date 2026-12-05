#pragma once

#include <stdint.h>

namespace voice_fan {

constexpr uint8_t commandHeader[] = {0xA1, 0x4A, 0x42};
constexpr uint8_t replyHeader = 0xA2;
constexpr uint8_t frameEnd = 0xFF;
constexpr uint32_t frameTimeoutMs = 100;

enum class Command : uint8_t {
  None = 0,
  Full = 0x01,
  Off = 0x02,
  Medium = 0x03,
  Auto = 0x04,
  Status = 0x05,
};

enum class Reply : uint8_t {
  FullSet = 0x11,
  OffSet = 0x12,
  MediumSet = 0x13,
  AutoSet = 0x14,
  Spinning = 0x21,
  Stopped = 0x22,
  TachUnavailable = 0x23,
  TemperatureProtection = 0x24,
  PwmUnavailable = 0x25,
};

class Decoder {
 public:
  Command push(uint8_t byte, uint32_t now) {
    if (now - lastByteAt_ >= frameTimeoutMs) index_ = 0;
    lastByteAt_ = now;

    if (index_ < sizeof(commandHeader) && byte == commandHeader[index_]) {
      ++index_;
      return Command::None;
    }
    if (index_ == sizeof(commandHeader) &&
        byte >= static_cast<uint8_t>(Command::Full) &&
        byte <= static_cast<uint8_t>(Command::Status)) {
      pending_ = static_cast<Command>(byte);
      ++index_;
      return Command::None;
    }
    const bool complete = index_ == sizeof(commandHeader) + 1 && byte == frameEnd;
    index_ = byte == commandHeader[0] ? 1 : 0;
    return complete ? pending_ : Command::None;
  }

 private:
  uint32_t lastByteAt_ = 0;
  uint8_t index_ = 0;
  Command pending_ = Command::None;
};

}  // namespace voice_fan
