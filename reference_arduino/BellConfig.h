#pragma once
#include <Arduino.h>
#include <RTClib.h>

// Hardware: standard ESP32 DevKit + DS3231
constexpr uint8_t LED_PIN = 2;
constexpr uint8_t RELAY_PIN = 16;
constexpr uint8_t Buzzer_PIN = 23;
constexpr uint8_t RTC_SDA = 21;
constexpr uint8_t RTC_SCL = 22;

constexpr size_t MAX_SCHEDULES = 20;
constexpr size_t MAX_DATES = 10;
constexpr size_t MAX_PROFILES = 8;
constexpr size_t MAX_HOLIDAYS = 20;
constexpr int DEFAULT_PROFILE_ID = 1;
constexpr size_t MAX_FLASH_JSON = 3500;  // NVS string is limited; leave headroom.
constexpr uint32_t MIN_RING_MS = 1000;
constexpr uint32_t MAX_RING_MS = 60000;

enum class ScheduleType : uint8_t { WEEKLY, DATES };

struct BellSchedule {
  int id = 0;
  int profileId = DEFAULT_PROFILE_ID; // Existing V1.5 schedules belong to Default.
  char name[25] = "Bell";
  ScheduleType type = ScheduleType::WEEKLY;
  uint8_t hour = 0;
  uint8_t minute = 0;
  uint32_t duration = 3000;  // milliseconds
  uint8_t daysMask = 0;     // Sun=bit0 ... Sat=bit6
  uint32_t dates[MAX_DATES] = {};
  uint8_t dateCount = 0;
  bool enabled = true;

  // RAM-only runtime state (not included in flash JSON).
  uint32_t lastRingDate = 0;
  bool pending = false;
};

extern RTC_DS3231 rtc;
extern BellSchedule schedules[MAX_SCHEDULES];
extern size_t scheduleCount;
extern bool rtcReady;
