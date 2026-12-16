#pragma once
#include "BellConfig.h"
#include <ArduinoJson.h>

enum class HolidayType : uint8_t { HOLIDAY, VACATION };

struct HolidayEntry {
  int id = 0;
  char name[25] = "Holiday";
  HolidayType type = HolidayType::HOLIDAY;
  uint32_t dates[MAX_DATES] = {};
  uint8_t dateCount = 0;
  uint32_t startDate = 0;  // VACATION: inclusive start
  uint32_t endDate = 0;    // VACATION: inclusive end
  bool enabled = true;
};

extern HolidayEntry holidays[MAX_HOLIDAYS];
extern size_t holidayCount;

int findHoliday(int id);
bool isHolidayDate(uint32_t dayKey);
bool applyHolidayFields(JsonObjectConst src, HolidayEntry &entry,
                        bool creating, String &error);
void writeHolidayJson(JsonObject dst, const HolidayEntry &entry);
bool saveHolidays(const HolidayEntry *entries, size_t count, String &error);
bool loadHolidays();
