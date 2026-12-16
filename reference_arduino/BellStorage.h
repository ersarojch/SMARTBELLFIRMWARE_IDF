#pragma once
#include "BellConfig.h"
#include <ArduinoJson.h>

bool loadSchedules();
bool saveSchedules(const BellSchedule *items, size_t count, String &error);
bool applyScheduleFields(JsonObjectConst fields, BellSchedule &item,
                         bool creating, String &error);
void writeScheduleJson(JsonObject dst, const BellSchedule &item);
String formatDateKey(uint32_t key);
uint32_t dateKey(const DateTime &dt);
bool readDateKey(const String &text, uint32_t &key);
bool readClockTime(const String &text, uint8_t &hour, uint8_t &minute);
