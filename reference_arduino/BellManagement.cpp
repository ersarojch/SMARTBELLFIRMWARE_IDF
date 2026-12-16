#include "BellManagement.h"
#include "BellProfiles.h"
#include "BellHolidays.h"
#include "BellConfig.h"
#include "BellScheduler.h"
#include "BellStorage.h"

static String response(const char *status, const String &cmd,
                       const String &message, int id = -1) {
  JsonDocument doc;
  doc["status"] = status;
  doc["cmd"] = cmd;
  doc["message"] = message;
  if (id > 0) doc["id"] = id;
  String out;
  serializeJson(doc, out);
  return out;
}

bool isManagementCommand(const String &cmd) {
  return cmd == "GET_PROFILES" || cmd == "ADD_PROFILE" ||
         cmd == "UPDATE_PROFILE" || cmd == "DELETE_PROFILE" ||
         cmd == "SET_ACTIVE_PROFILE" ||
         cmd == "GET_HOLIDAYS" || cmd == "ADD_HOLIDAY" ||
         cmd == "UPDATE_HOLIDAY" || cmd == "DELETE_HOLIDAY" ||
         cmd == "CLEAR_HOLIDAYS";
}

static String handleProfiles(const String &cmd, JsonObjectConst request) {
  if (cmd == "GET_PROFILES") {
    JsonDocument doc;
    doc["status"] = "success";
    doc["cmd"] = cmd;
    doc["active_profile_id"] = activeProfileId;
    doc["count"] = profileCount;
    JsonArray arr = doc["profiles"].to<JsonArray>();
    for (size_t i = 0; i < profileCount; ++i) {
      JsonObject obj = arr.add<JsonObject>();
      writeProfileJson(obj, profiles[i]);
      int associated = 0;
      for (size_t j = 0; j < scheduleCount; ++j)
        if (schedules[j].profileId == profiles[i].id) ++associated;
      obj["schedule_count"] = associated;
    }
    String out;
    serializeJson(doc, out);
    return out;
  }

  if (!request["id"].is<int>() || request["id"].as<int>() <= 0) {
    return response("error", cmd, "A positive profile id is required");
  }
  int id = request["id"].as<int>();
  int idx = findProfile(id);

  ScheduleProfile candidate[MAX_PROFILES];
  for (size_t i = 0; i < profileCount; ++i) candidate[i] = profiles[i];
  size_t count = profileCount;
  int nextActive = activeProfileId;
  String error;

  if (cmd == "ADD_PROFILE") {
    if (idx >= 0) return response("error", cmd, "Profile ID already exists", id);
    if (count >= MAX_PROFILES) return response("error", cmd, "Maximum 8 profiles reached");
    ScheduleProfile item;
    if (!applyProfileFields(request, item, true, error))
      return response("error", cmd, error, id);
    candidate[count++] = item;
  } else if (cmd == "UPDATE_PROFILE") {
    if (idx < 0) return response("error", cmd, "Profile not found", id);
    if (!applyProfileFields(request, candidate[idx], false, error))
      return response("error", cmd, error, id);
    if (id == activeProfileId && !candidate[idx].enabled)
      return response("error", cmd, "Cannot disable the active profile", id);
  } else if (cmd == "DELETE_PROFILE") {
    if (idx < 0) return response("error", cmd, "Profile not found", id);
    if (id == DEFAULT_PROFILE_ID)
      return response("error", cmd, "Default profile cannot be deleted", id);
    if (id == activeProfileId)
      return response("error", cmd, "Switch to another profile first", id);
    for (size_t i = 0; i < scheduleCount; ++i) {
      if (schedules[i].profileId == id) {
        return response("error", cmd,
                        "Profile has schedules; move/delete them before deleting profile", id);
      }
    }
    for (size_t i = idx; i + 1 < count; ++i) candidate[i] = candidate[i + 1];
    --count;
  } else if (cmd == "SET_ACTIVE_PROFILE") {
    if (idx < 0) return response("error", cmd, "Profile not found", id);
    if (!candidate[idx].enabled)
      return response("error", cmd, "Disabled profile cannot be activated", id);
    nextActive = id;
  } else {
    return response("error", cmd, "Unknown profile command");
  }

  if (!saveProfiles(candidate, count, nextActive, error))
    return response("error", cmd, "Flash save failed: " + error, id);

  for (size_t i = 0; i < count; ++i) profiles[i] = candidate[i];
  profileCount = count;
  bool switched = activeProfileId != nextActive;
  activeProfileId = nextActive;
  if (switched) schedulerRulesChanged();

  if (cmd == "SET_ACTIVE_PROFILE")
    return response("success", cmd, "Active profile changed and saved to flash", id);
  if (cmd == "DELETE_PROFILE")
    return response("success", cmd, "Profile deleted from flash", id);
  if (cmd == "UPDATE_PROFILE")
    return response("success", cmd, "Profile updated and saved to flash", id);
  return response("success", cmd, "Profile created and saved to flash", id);
}

static String handleHolidays(const String &cmd, JsonObjectConst request) {
  if (cmd == "GET_HOLIDAYS") {
    JsonDocument doc;
    doc["status"] = "success";
    doc["cmd"] = cmd;
    doc["count"] = holidayCount;
    JsonArray arr = doc["holidays"].to<JsonArray>();
    for (size_t i = 0; i < holidayCount; ++i)
      writeHolidayJson(arr.add<JsonObject>(), holidays[i]);
    String out;
    serializeJson(doc, out);
    return out;
  }

  HolidayEntry candidate[MAX_HOLIDAYS];
  for (size_t i = 0; i < holidayCount; ++i) candidate[i] = holidays[i];
  size_t count = holidayCount;
  String error;
  int id = -1;

  if (cmd == "CLEAR_HOLIDAYS") {
    if (!request["confirm"].is<bool>() || !request["confirm"].as<bool>())
      return response("error", cmd, "Use confirm:true to clear all holidays");
    count = 0;
  } else {
    if (!request["id"].is<int>() || request["id"].as<int>() <= 0)
      return response("error", cmd, "A positive holiday id is required");
    id = request["id"].as<int>();
    int idx = findHoliday(id);
    if (cmd == "ADD_HOLIDAY") {
      if (idx >= 0) return response("error", cmd, "Holiday ID already exists", id);
      if (count >= MAX_HOLIDAYS) return response("error", cmd, "Maximum 20 holiday records reached");
      HolidayEntry h;
      if (!applyHolidayFields(request, h, true, error))
        return response("error", cmd, error, id);
      candidate[count++] = h;
    } else if (cmd == "UPDATE_HOLIDAY") {
      if (idx < 0) return response("error", cmd, "Holiday not found", id);
      if (!applyHolidayFields(request, candidate[idx], false, error))
        return response("error", cmd, error, id);
    } else if (cmd == "DELETE_HOLIDAY") {
      if (idx < 0) return response("error", cmd, "Holiday not found", id);
      for (size_t i = idx; i + 1 < count; ++i) candidate[i] = candidate[i + 1];
      --count;
    } else {
      return response("error", cmd, "Unknown holiday command");
    }
  }

  if (!saveHolidays(candidate, count, error))
    return response("error", cmd, "Flash save failed: " + error, id);
  for (size_t i = 0; i < count; ++i) holidays[i] = candidate[i];
  holidayCount = count;
  schedulerRulesChanged();

  if (cmd == "CLEAR_HOLIDAYS")
    return response("success", cmd, "All holidays deleted from flash");
  if (cmd == "ADD_HOLIDAY")
    return response("success", cmd, "Holiday/vacation added and saved to flash", id);
  if (cmd == "UPDATE_HOLIDAY")
    return response("success", cmd, "Holiday/vacation updated and saved to flash", id);
  return response("success", cmd, "Holiday/vacation deleted from flash", id);
}

String handleManagementCommand(const String &cmd, JsonObjectConst request) {
  if (cmd.endsWith("_PROFILE") || cmd == "GET_PROFILES" || cmd == "ADD_PROFILE" ||
      cmd == "UPDATE_PROFILE" || cmd == "DELETE_PROFILE") {
    return handleProfiles(cmd, request);
  }
  return handleHolidays(cmd, request);
}
