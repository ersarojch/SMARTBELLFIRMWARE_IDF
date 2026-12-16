#include "BellHolidays.h"
#include "BellStorage.h"
#include <Preferences.h>
#include <cstring>

HolidayEntry holidays[MAX_HOLIDAYS];
size_t holidayCount = 0;

static const char *NVS_NS = "smartbell";
static const char *NVS_KEY = "holidays";
static constexpr size_t HOLIDAY_JSON_LIMIT = 3500;

int findHoliday(int id) {
  for (size_t i = 0; i < holidayCount; ++i) {
    if (holidays[i].id == id) return (int)i;
  }
  return -1;
}

bool isHolidayDate(uint32_t date) {
  for (size_t i = 0; i < holidayCount; ++i) {
    const HolidayEntry &h = holidays[i];
    if (!h.enabled) continue;
    if (h.type == HolidayType::VACATION) {
      if (date >= h.startDate && date <= h.endDate) return true;
    } else {
      for (uint8_t j = 0; j < h.dateCount; ++j) {
        if (h.dates[j] == date) return true;
      }
    }
  }
  return false;
}

bool applyHolidayFields(JsonObjectConst src, HolidayEntry &h,
                        bool creating, String &error) {
  if (creating) {
    if (!src["id"].is<int>() || src["id"].as<int>() <= 0 ||
        !src["type"].is<const char*>() || !src["name"].is<const char*>()) {
      error = "New holiday needs positive id, name and type";
      return false;
    }
    h.id = src["id"].as<int>();
  }
  bool typeChanged = false;
  if (!src["type"].isNull()) {
    if (!src["type"].is<const char*>()) {
      error = "type must be HOLIDAY or VACATION"; return false;
    }
    String type = src["type"].as<String>();
    HolidayType next;
    if (type == "HOLIDAY") next = HolidayType::HOLIDAY;
    else if (type == "VACATION") next = HolidayType::VACATION;
    else { error = "type must be HOLIDAY or VACATION"; return false; }
    typeChanged = next != h.type;
    h.type = next;
    if (typeChanged) {
      h.dateCount = 0;
      h.startDate = 0;
      h.endDate = 0;
    }
  }
  if (!src["name"].isNull()) {
    if (!src["name"].is<const char*>()) { error = "name must be text"; return false; }
    const char *name = src["name"].as<const char*>();
    if (!strlen(name) || strlen(name) >= sizeof(h.name)) {
      error = "Holiday name must be 1..24 bytes"; return false;
    }
    strncpy(h.name, name, sizeof(h.name) - 1);
    h.name[sizeof(h.name) - 1] = '\0';
  }
  if (!src["enabled"].isNull()) {
    if (!src["enabled"].is<bool>()) { error = "enabled must be boolean"; return false; }
    h.enabled = src["enabled"].as<bool>();
  }

  if (h.type == HolidayType::HOLIDAY) {
    if (!src["start_date"].isNull() || !src["end_date"].isNull()) {
      error = "HOLIDAY requires dates, not start_date/end_date"; return false;
    }
    if (!src["dates"].isNull()) {
      if (!src["dates"].is<JsonArrayConst>()) { error = "dates must be an array"; return false; }
      uint32_t result[MAX_DATES] = {};
      uint8_t count = 0;
      for (JsonVariantConst item : src["dates"].as<JsonArrayConst>()) {
        uint32_t key;
        if (!item.is<const char*>() || !readDateKey(item.as<String>(), key)) {
          error = "Invalid date; use YYYY-MM-DD (2000..2099)";
          return false;
        }
        bool found = false;
        for (uint8_t j = 0; j < count; ++j) if (result[j] == key) found = true;
        if (found) continue;
        if (count >= MAX_DATES) { error = "Maximum 10 dates per holiday"; return false; }
        result[count++] = key;
      }
      memcpy(h.dates, result, sizeof(result));
      h.dateCount = count;
    }
    if (!h.dateCount) { error = "HOLIDAY needs at least one date"; return false; }
  } else {
    if (!src["dates"].isNull()) {
      error = "VACATION requires start_date/end_date, not dates"; return false;
    }
    if (!src["start_date"].isNull()) {
      if (!src["start_date"].is<const char*>() ||
          !readDateKey(src["start_date"].as<String>(), h.startDate)) {
        error = "Invalid start_date YYYY-MM-DD"; return false;
      }
    }
    if (!src["end_date"].isNull()) {
      if (!src["end_date"].is<const char*>() ||
          !readDateKey(src["end_date"].as<String>(), h.endDate)) {
        error = "Invalid end_date YYYY-MM-DD"; return false;
      }
    }
    if (h.startDate == 0 || h.endDate == 0 || h.startDate > h.endDate) {
      error = "VACATION needs valid start_date <= end_date"; return false;
    }
  }
  return true;
}

void writeHolidayJson(JsonObject dst, const HolidayEntry &h) {
  dst["id"] = h.id;
  dst["name"] = h.name;
  dst["type"] = h.type == HolidayType::HOLIDAY ? "HOLIDAY" : "VACATION";
  if (h.type == HolidayType::HOLIDAY) {
    JsonArray list = dst["dates"].to<JsonArray>();
    for (uint8_t i = 0; i < h.dateCount; ++i) list.add(formatDateKey(h.dates[i]));
  } else {
    dst["start_date"] = formatDateKey(h.startDate);
    dst["end_date"] = formatDateKey(h.endDate);
  }
  dst["enabled"] = h.enabled;
}

bool saveHolidays(const HolidayEntry *entries, size_t count, String &error) {
  JsonDocument doc;
  JsonArray arr = doc.to<JsonArray>();
  for (size_t i = 0; i < count; ++i) writeHolidayJson(arr.add<JsonObject>(), entries[i]);
  if (doc.overflowed()) { error = "Insufficient RAM serializing holidays"; return false; }
  String payload;
  serializeJson(doc, payload);
  if (payload.length() > HOLIDAY_JSON_LIMIT) {
    error = "Holiday JSON exceeds 3500 bytes"; return false;
  }
  Preferences pref;
  if (!pref.begin(NVS_NS, false)) {
    error = "Cannot open flash for holidays"; return false;
  }
  size_t written = pref.putString(NVS_KEY, payload);
  pref.end();
  if (written != payload.length()) {
    error = "Failed writing holidays to flash"; return false;
  }
  return true;
}

bool loadHolidays() {
  holidayCount = 0;
  Preferences pref;
  if (!pref.begin(NVS_NS, true)) {
    Serial.println("[Holidays] WARNING: Flash unavailable");
    return false;
  }
  String saved = pref.getString(NVS_KEY, "[]");
  pref.end();
  JsonDocument doc;
  if (deserializeJson(doc, saved) || !doc.is<JsonArray>()) {
    Serial.println("[Holidays] WARNING: Invalid stored holidays. Flash not erased.");
    return false;
  }
  HolidayEntry candidates[MAX_HOLIDAYS];
  size_t count = 0;
  for (JsonVariantConst entry : doc.as<JsonArrayConst>()) {
    if (!entry.is<JsonObjectConst>() || count >= MAX_HOLIDAYS) return false;
    HolidayEntry h;
    String error;
    if (!applyHolidayFields(entry.as<JsonObjectConst>(), h, true, error)) {
      Serial.printf("[Holidays] WARNING: %s\n", error.c_str());
      return false;
    }
    for (size_t j = 0; j < count; ++j) if (candidates[j].id == h.id) return false;
    candidates[count++] = h;
  }
  for (size_t i = 0; i < count; ++i) holidays[i] = candidates[i];
  holidayCount = count;
  return true;
}
