#include "BellStorage.h"
#include <Preferences.h>
#include <cstring>

static bool isNumber(char c) { return c >= '0' && c <= '9'; }

static bool isValidDate(int year, int month, int day) {
  if (year < 2000 || year > 2099 || month < 1 || month > 12 || day < 1) return false;
  const uint8_t lengths[] = {31,28,31,30,31,30,31,31,30,31,30,31};
  int maxDays = lengths[month - 1];
  if (month == 2 && (year % 4 == 0) && (year % 100 != 0 || year % 400 == 0)) maxDays = 29;
  return day <= maxDays;
}

uint32_t dateKey(const DateTime &dt) {
  return uint32_t(dt.year()) * 10000UL + uint32_t(dt.month()) * 100UL + dt.day();
}

String formatDateKey(uint32_t key) {
  char out[11];
  snprintf(out, sizeof(out), "%04lu-%02lu-%02lu",
           (unsigned long)(key / 10000UL),
           (unsigned long)((key / 100UL) % 100UL),
           (unsigned long)(key % 100UL));
  return String(out);
}

bool readDateKey(const String &text, uint32_t &key) {
  if (text.length() != 10 || text[4] != '-' || text[7] != '-') return false;
  for (int i = 0; i < 10; ++i) if (i != 4 && i != 7 && !isNumber(text[i])) return false;
  int y = text.substring(0, 4).toInt();
  int m = text.substring(5, 7).toInt();
  int d = text.substring(8, 10).toInt();
  if (!isValidDate(y, m, d)) return false;
  key = uint32_t(y) * 10000UL + uint32_t(m) * 100UL + d;
  return true;
}

bool readClockTime(const String &text, uint8_t &hour, uint8_t &minute) {
  if (text.length() != 5 || text[2] != ':' ||
      !isNumber(text[0]) || !isNumber(text[1]) ||
      !isNumber(text[3]) || !isNumber(text[4])) return false;
  int h = text.substring(0, 2).toInt();
  int m = text.substring(3, 5).toInt();
  if (h > 23 || m > 59) return false;
  hour = h;
  minute = m;
  return true;
}

void writeScheduleJson(JsonObject dst, const BellSchedule &item) {
  dst["id"] = item.id;
  dst["profile_id"] = item.profileId;
  dst["name"] = item.name;
  dst["type"] = (item.type == ScheduleType::WEEKLY) ? "WEEKLY" : "DATES";
  if (item.type == ScheduleType::WEEKLY) {
    JsonArray days = dst["days"].to<JsonArray>();
    for (int day = 0; day < 7; ++day) if (item.daysMask & (1 << day)) days.add(day);
  } else {
    JsonArray dates = dst["dates"].to<JsonArray>();
    for (int i = 0; i < item.dateCount; ++i) dates.add(formatDateKey(item.dates[i]));
  }
  char timeText[6];
  snprintf(timeText, sizeof(timeText), "%02d:%02d", item.hour, item.minute);
  dst["time"] = timeText;
  dst["duration"] = item.duration;
  dst["enabled"] = item.enabled;
}

bool applyScheduleFields(JsonObjectConst src, BellSchedule &item,
                         bool creating, String &error) {
  if (creating) {
    if (!src["id"].is<int>() || src["id"].as<int>() <= 0) {
      error = "id must be a positive integer"; return false;
    }
    item.id = src["id"].as<int>();
    if (!src["type"].is<const char*>() || !src["time"].is<const char*>() ||
        !src["duration"].is<int>()) {
      error = "new schedule needs type, time, duration, and id"; return false;
    }
  }

  // V1.5 compatibility: schedules missing profile_id belong to Default (1).
  // A new schedule may override profile_id; the command layer checks existence.
  if (!src["profile_id"].isNull()) {
    if (!src["profile_id"].is<int>() || src["profile_id"].as<int>() <= 0) {
      error = "profile_id must be a positive integer"; return false;
    }
    item.profileId = src["profile_id"].as<int>();
  }

  bool changedType = false;
  if (!src["type"].isNull()) {
    if (!src["type"].is<const char*>()) { error = "type must be a string"; return false; }
    String type = src["type"].as<String>();
    ScheduleType next;
    if (type == "WEEKLY") next = ScheduleType::WEEKLY;
    else if (type == "DATES") next = ScheduleType::DATES;
    else { error = "type must be WEEKLY or DATES"; return false; }
    changedType = next != item.type;
    item.type = next;
    if (changedType) {
      item.daysMask = 0;
      item.dateCount = 0;
    }
  }

  if (!src["name"].isNull()) {
    if (!src["name"].is<const char*>()) { error = "name must be text"; return false; }
    const char *name = src["name"].as<const char*>();
    if (strlen(name) == 0 || strlen(name) >= sizeof(item.name)) {
      error = "name must contain 1 to 24 characters"; return false;
    }
    snprintf(item.name, sizeof(item.name), "%s", name);
  }

  if (!src["time"].isNull()) {
    if (!src["time"].is<const char*>() ||
        !readClockTime(src["time"].as<String>(), item.hour, item.minute)) {
      error = "time must be HH:MM (24-hour format)"; return false;
    }
  }

  if (!src["duration"].isNull()) {
    if (!src["duration"].is<int>() ||
        src["duration"].as<int>() < int(MIN_RING_MS) ||
        src["duration"].as<int>() > int(MAX_RING_MS)) {
      error = "duration must be 1000..60000 milliseconds"; return false;
    }
    item.duration = src["duration"].as<int>();
  }
  if (!src["enabled"].isNull()) {
    if (!src["enabled"].is<bool>()) { error = "enabled must be true or false"; return false; }
    item.enabled = src["enabled"].as<bool>();
  }

  if (item.type == ScheduleType::WEEKLY) {
    if (!src["dates"].isNull()) { error = "WEEKLY schedules use days, not dates"; return false; }
    if (!src["days"].isNull()) {
      if (!src["days"].is<JsonArrayConst>()) { error = "days must be an array"; return false; }
      uint8_t mask = 0;
      for (JsonVariantConst day : src["days"].as<JsonArrayConst>()) {
        if (!day.is<int>() || day.as<int>() < 0 || day.as<int>() > 6) {
          error = "days must contain numbers 0..6 (Sun..Sat)"; return false;
        }
        mask |= (1 << day.as<int>());
      }
      item.daysMask = mask;
    }
    if (!item.daysMask) { error = "WEEKLY needs at least one valid day"; return false; }
    item.dateCount = 0;
  } else {
    if (!src["days"].isNull()) { error = "DATES schedules use dates, not days"; return false; }
    if (!src["dates"].isNull()) {
      if (!src["dates"].is<JsonArrayConst>()) { error = "dates must be an array"; return false; }
      uint8_t count = 0;
      uint32_t values[MAX_DATES] = {};
      for (JsonVariantConst value : src["dates"].as<JsonArrayConst>()) {
        uint32_t key;
        if (!value.is<const char*>() || !readDateKey(value.as<String>(), key)) {
          error = "dates must be valid YYYY-MM-DD values (2000..2099)"; return false;
        }
        bool duplicated = false;
        for (int i = 0; i < count; ++i) if (values[i] == key) duplicated = true;
        if (duplicated) continue;
        if (count >= MAX_DATES) { error = "too many dates in one schedule (max 10)"; return false; }
        values[count++] = key;
      }
      memcpy(item.dates, values, sizeof(values));
      item.dateCount = count;
    }
    if (!item.dateCount) { error = "DATES needs at least one date"; return false; }
    item.daysMask = 0;
  }

  if (changedType && item.type == ScheduleType::WEEKLY && src["days"].isNull()) {
    error = "changing to WEEKLY requires days"; return false;
  }
  if (changedType && item.type == ScheduleType::DATES && src["dates"].isNull()) {
    error = "changing to DATES requires dates"; return false;
  }
  return true;
}

bool saveSchedules(const BellSchedule *items, size_t count, String &error) {
  JsonDocument data;
  JsonArray arr = data.to<JsonArray>();
  for (size_t i = 0; i < count; ++i) {
    JsonObject obj = arr.add<JsonObject>();
    writeScheduleJson(obj, items[i]);
  }
  if (data.overflowed()) {
    error = "not enough RAM to serialize schedules";
    return false;
  }
  String payload;
  serializeJson(data, payload);
  if (payload.length() > MAX_FLASH_JSON) {
    error = "schedule JSON exceeds 3500 bytes; delete some schedules/dates";
    return false;
  }
  Preferences prefs;
  if (!prefs.begin("smartbell", false)) {
    error = "cannot open ESP32 flash storage";
    return false;
  }
  size_t written = prefs.putString("list", payload); // reuse prior test namespace/key
  prefs.end();
  if (written != payload.length()) {
    error = "NVS write failed; old schedules kept in RAM";
    return false;
  }
  return true;
}

bool loadSchedules() {
  scheduleCount = 0;
  Preferences prefs;
  if (!prefs.begin("smartbell", true)) {
    Serial.println("WARNING: Unable to open stored schedules");
    return false;
  }
  String saved = prefs.getString("list", "[]");
  prefs.end();
  JsonDocument doc;
  if (deserializeJson(doc, saved) || !doc.is<JsonArray>()) {
    Serial.println("WARNING: Stored schedules are invalid; existing flash not erased");
    return false;
  }
  for (JsonVariantConst value : doc.as<JsonArrayConst>()) {
    if (!value.is<JsonObjectConst>() || scheduleCount >= MAX_SCHEDULES) continue;
    BellSchedule schedule;
    String problem;
    if (!applyScheduleFields(value.as<JsonObjectConst>(), schedule, true, problem)) {
      Serial.printf("WARNING: Skipping invalid saved schedule: %s\n", problem.c_str());
      continue;
    }
    bool exists = false;
    for (size_t i = 0; i < scheduleCount; ++i) if (schedules[i].id == schedule.id) exists = true;
    if (!exists) schedules[scheduleCount++] = schedule;
  }
  return true;
}
