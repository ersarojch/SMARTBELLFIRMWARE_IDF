#include "BellCommands.h"
#include "BellConfig.h"
#include "BellStorage.h"
#include "BellScheduler.h"
#include "BellProfiles.h"
#include "BellHolidays.h"
#include "BellManagement.h"
#include <ArduinoJson.h>

static String jsonResponse(const char *status, const String &cmd,
                           const String &message, int id = -1) {
  JsonDocument reply;
  reply["status"] = status;
  reply["cmd"] = cmd;
  reply["message"] = message;
  if (id > 0) reply["id"] = id;
  String result;
  serializeJson(reply, result);
  return result;
}

static int findSchedule(int id) {
  for (size_t i = 0; i < scheduleCount; ++i) {
    if (schedules[i].id == id) return int(i);
  }
  return -1;
}

static String listSchedules(JsonObjectConst request) {
  // GET_SCHEDULES defaults to the active timetable. Optional:
  // {"cmd":"GET_SCHEDULES","profile_id":2} or {"cmd":"GET_SCHEDULES","all":true}
  bool all = !request["all"].isNull() && request["all"].is<bool>() &&
             request["all"].as<bool>();
  int profileId = activeProfileId;
  if (!request["profile_id"].isNull() && request["profile_id"].is<int>())
    profileId = request["profile_id"].as<int>();
  if (!all && findProfile(profileId) < 0) {
    return jsonResponse("error", "GET_SCHEDULES", "Profile not found", profileId);
  }
  JsonDocument response;
  response["status"] = "success";
  response["cmd"] = "GET_SCHEDULES";
  response["message"] = "Schedules loaded from ESP32 memory";
  response["active_profile_id"] = activeProfileId;
  if (!all) response["profile_id"] = profileId;
  int visibleCount = 0;
  for (size_t i = 0; i < scheduleCount; ++i)
    if (all || schedules[i].profileId == profileId) ++visibleCount;
  response["count"] = visibleCount;
  JsonArray list = response["schedules"].to<JsonArray>();
  for (size_t i = 0; i < scheduleCount; ++i) {
    if (all || schedules[i].profileId == profileId)
      writeScheduleJson(list.add<JsonObject>(), schedules[i]);
  }
  String result;
  serializeJson(response, result);
  return result;
}

static bool readRtcInput(const String &text, DateTime &dt) {
  if (text.length() != 19 || text[10] != 'T' || text[13] != ':' || text[16] != ':') return false;
  uint32_t key;
  uint8_t hour, minute;
  if (!readDateKey(text.substring(0, 10), key) ||
      !readClockTime(text.substring(11, 16), hour, minute)) return false;
  if (text[17] < '0' || text[17] > '9' || text[18] < '0' || text[18] > '9') return false;
  int second = text.substring(17, 19).toInt();
  if (second > 59) return false;
  dt = DateTime(key / 10000UL, (key / 100UL) % 100UL, key % 100UL,
                hour, minute, second);
  return true;
}

String handleJsonCommand(const String &jsonLine) {
  JsonDocument input;
  DeserializationError parseError = deserializeJson(input, jsonLine);
  if (parseError || !input.is<JsonObject>()) {
    return jsonResponse("error", "UNKNOWN", "Invalid JSON command");
  }
  JsonObjectConst request = input.as<JsonObjectConst>();
  if (!request["cmd"].is<const char*>()) {
    return jsonResponse("error", "UNKNOWN", "cmd must be a string");
  }
  String cmd = request["cmd"].as<String>();

  if (isManagementCommand(cmd)) return handleManagementCommand(cmd, request);

  if (cmd == "GET_SCHEDULES") {
    if (!request["all"].isNull() && !request["all"].is<bool>())
      return jsonResponse("error", cmd, "all must be boolean");
    if (!request["profile_id"].isNull() && !request["profile_id"].is<int>())
      return jsonResponse("error", cmd, "profile_id must be integer");
    return listSchedules(request);
  }

  if (cmd == "GET_TIME") {
    DateTime now = rtc.now();
    char stamp[22];
    snprintf(stamp, sizeof(stamp), "%04d-%02d-%02dT%02d:%02d:%02d",
             now.year(), now.month(), now.day(), now.hour(), now.minute(), now.second());
    JsonDocument reply;
    reply["status"] = "success";
    reply["cmd"] = "GET_TIME";
    reply["rtc_ready"] = rtcReady;
    reply["datetime"] = stamp;
    String result;
    serializeJson(reply, result);
    return result;
  }

  if (cmd == "SYNC_RTC") {
    if (!request["datetime"].is<const char*>()) {
      return jsonResponse("error", cmd, "datetime is required: YYYY-MM-DDTHH:MM:SS");
    }
    DateTime timestamp;
    if (!readRtcInput(request["datetime"].as<String>(), timestamp)) {
      return jsonResponse("error", cmd, "Invalid local datetime; use YYYY-MM-DDTHH:MM:SS");
    }
    rtc.adjust(timestamp);
    rtcReady = true;
    schedulerClockChanged();
    return jsonResponse("success", cmd,
                        "DS3231 RTC synchronized to supplied local date/time");
  }

  if (cmd == "TEST_BELL") {
    if (!request["duration"].is<int>() ||
        request["duration"].as<int>() < int(MIN_RING_MS) ||
        request["duration"].as<int>() > int(MAX_RING_MS)) {
      return jsonResponse("error", cmd, "duration must be 1000..60000 milliseconds");
    }
    if (!startManualBell(request["duration"].as<uint32_t>())) {
      return jsonResponse("error", cmd, "Bell is already ringing");
    }
    return jsonResponse("success", cmd, "Manual LED test started");
  }

  if (cmd == "STOP_BELL") {
    stopAllBells();
    return jsonResponse("success", cmd, "Bell stopped and pending rings cleared");
  }

  // Take a local copy and only update the live schedules if NVS save succeeds.
  BellSchedule candidate[MAX_SCHEDULES];
  for (size_t i = 0; i < scheduleCount; ++i) candidate[i] = schedules[i];
  size_t nextCount = scheduleCount;
  int targetId = -1;
  String saveError;

  if (cmd == "CLEAR_SCHEDULES") {
    if (!request["confirm"].is<bool>() || !request["confirm"].as<bool>()) {
      return jsonResponse("error", cmd, "Use confirm:true to erase all schedules");
    }
    nextCount = 0;
  } else if (cmd == "ADD_SCHEDULE" || cmd == "UPDATE_SCHEDULE" ||
             cmd == "DELETE_SCHEDULE") {
    if (!request["id"].is<int>() || request["id"].as<int>() <= 0) {
      return jsonResponse("error", cmd, "A positive id is required");
    }
    targetId = request["id"].as<int>();
    int idx = findSchedule(targetId);

    if (cmd == "ADD_SCHEDULE") {
      if (idx >= 0) return jsonResponse("error", cmd, "Schedule ID already exists", targetId);
      if (nextCount >= MAX_SCHEDULES) return jsonResponse("error", cmd, "Maximum 20 schedules reached");
      BellSchedule item;
      item.profileId = activeProfileId;  // Older app JSON needs no profile_id.
      if (!applyScheduleFields(request, item, true, saveError)) {
        return jsonResponse("error", cmd, saveError, targetId);
      }
      if (findProfile(item.profileId) < 0)
        return jsonResponse("error", cmd, "Target profile does not exist", targetId);
      candidate[nextCount++] = item;
    } else if (cmd == "UPDATE_SCHEDULE") {
      if (idx < 0) return jsonResponse("error", cmd, "Schedule ID not found", targetId);
      if (!applyScheduleFields(request, candidate[idx], false, saveError)) {
        return jsonResponse("error", cmd, saveError, targetId);
      }
      if (findProfile(candidate[idx].profileId) < 0)
        return jsonResponse("error", cmd, "Target profile does not exist", targetId);
    } else {
      if (idx < 0) return jsonResponse("error", cmd, "Schedule ID not found", targetId);
      for (size_t i = idx; i + 1 < nextCount; ++i) candidate[i] = candidate[i + 1];
      --nextCount;
    }
  } else {
    return jsonResponse("error", cmd, "Unknown command");
  }

  if (!saveSchedules(candidate, nextCount, saveError)) {
    return jsonResponse("error", cmd, "Unable to save changes to flash: " + saveError, targetId);
  }

  for (size_t i = 0; i < nextCount; ++i) schedules[i] = candidate[i];
  scheduleCount = nextCount;

  if (cmd == "ADD_SCHEDULE" || cmd == "UPDATE_SCHEDULE") {
    schedulerScheduleChanged(targetId);
  } else {
    // Clear queued events referencing removed schedules.
    schedulerRulesChanged();
  }
  if (cmd == "CLEAR_SCHEDULES") {
    return jsonResponse("success", cmd, "All schedules deleted from flash");
  }
  if (cmd == "ADD_SCHEDULE") {
    return jsonResponse("success", cmd,
                        "Schedule " + String(targetId) + " added and saved to flash", targetId);
  }
  if (cmd == "UPDATE_SCHEDULE") {
    return jsonResponse("success", cmd,
                        "Schedule " + String(targetId) + " updated and saved to flash", targetId);
  }
  return jsonResponse("success", cmd,
                      "Schedule " + String(targetId) + " deleted from flash", targetId);
}

void pollSerialCommands() {
  static String inputLine;
  static bool overLimit = false;
  while (Serial.available()) {
    char c = char(Serial.read());
    if (c == '\r') continue;
    if (c == '\n') {
      inputLine.trim();
      if (overLimit) {
        Serial.println(jsonResponse("error", "UNKNOWN", "Command too long (max 1200 chars)"));
      } else if (inputLine.length()) {
        Serial.println(handleJsonCommand(inputLine));
      }
      inputLine = "";
      overLimit = false;
    } else if (!overLimit) {
      if (inputLine.length() < 1200) inputLine += c;
      else overLimit = true;
    }
  }
}
