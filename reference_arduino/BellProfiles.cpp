#include "BellProfiles.h"
#include <Preferences.h>
#include <cstring>

ScheduleProfile profiles[MAX_PROFILES];
size_t profileCount = 0;
int activeProfileId = DEFAULT_PROFILE_ID;

static const char *NVS_NS = "smartbell";
static const char *NVS_KEY = "profiles";
static constexpr size_t PROFILE_JSON_LIMIT = 3000;

int findProfile(int id) {
  for (size_t i = 0; i < profileCount; ++i) {
    if (profiles[i].id == id) return (int)i;
  }
  return -1;
}

bool profileIsActiveAndEnabled(int id) {
  int i = findProfile(id);
  return i >= 0 && id == activeProfileId && profiles[i].enabled;
}

void writeProfileJson(JsonObject dst, const ScheduleProfile &p) {
  dst["id"] = p.id;
  dst["name"] = p.name;
  dst["description"] = p.description;
  dst["enabled"] = p.enabled;
}

bool applyProfileFields(JsonObjectConst src, ScheduleProfile &p,
                        bool creating, String &error) {
  if (creating) {
    if (!src["id"].is<int>() || src["id"].as<int>() <= 0) {
      error = "Profile id must be a positive integer";
      return false;
    }
    if (!src["name"].is<const char*>()) {
      error = "New profile requires name";
      return false;
    }
    p.id = src["id"].as<int>();
  }
  if (!src["name"].isNull()) {
    if (!src["name"].is<const char*>()) {
      error = "name must be text"; return false;
    }
    const char *name = src["name"].as<const char*>();
    if (!name || strlen(name) == 0 || strlen(name) >= sizeof(p.name)) {
      error = "Profile name must be 1..24 bytes"; return false;
    }
    strncpy(p.name, name, sizeof(p.name) - 1);
    p.name[sizeof(p.name) - 1] = '\0';
  }
  if (!src["description"].isNull()) {
    if (!src["description"].is<const char*>()) {
      error = "description must be text"; return false;
    }
    const char *description = src["description"].as<const char*>();
    if (strlen(description) >= sizeof(p.description)) {
      error = "description must be at most 64 bytes"; return false;
    }
    strncpy(p.description, description, sizeof(p.description) - 1);
    p.description[sizeof(p.description) - 1] = '\0';
  }
  if (!src["enabled"].isNull()) {
    if (!src["enabled"].is<bool>()) {
      error = "enabled must be true or false"; return false;
    }
    p.enabled = src["enabled"].as<bool>();
  }
  return true;
}

bool saveProfiles(const ScheduleProfile *entries, size_t count,
                  int activeId, String &error) {
  JsonDocument doc;
  doc["active_profile_id"] = activeId;
  JsonArray arr = doc["profiles"].to<JsonArray>();
  for (size_t i = 0; i < count; ++i) {
    writeProfileJson(arr.add<JsonObject>(), entries[i]);
  }
  if (doc.overflowed()) {
    error = "Insufficient RAM serializing profiles"; return false;
  }
  String payload;
  serializeJson(doc, payload);
  if (payload.length() > PROFILE_JSON_LIMIT) {
    error = "Profiles JSON exceeds 3000 bytes"; return false;
  }
  Preferences pref;
  if (!pref.begin(NVS_NS, false)) {
    error = "Cannot open flash for profiles"; return false;
  }
  size_t written = pref.putString(NVS_KEY, payload);
  pref.end();
  if (written != payload.length()) {
    error = "Could not save profiles to flash"; return false;
  }
  return true;
}

bool loadProfiles() {
  profileCount = 0;
  activeProfileId = DEFAULT_PROFILE_ID;
  ScheduleProfile standard;
  standard.id = DEFAULT_PROFILE_ID;
  strncpy(standard.name, "Default", sizeof(standard.name));
  profiles[profileCount++] = standard;

  Preferences pref;
  if (!pref.begin(NVS_NS, true)) {
    // Fresh ESP32 may not have a smartbell namespace yet. Persist Default.
    String error;
    if (saveProfiles(profiles, profileCount, activeProfileId, error)) return true;
    Serial.printf("[Profiles] WARNING: Default not saved: %s\n", error.c_str());
    return false;
  }
  bool hasData = pref.isKey(NVS_KEY);
  String saved = hasData ? pref.getString(NVS_KEY, "") : "";
  pref.end();

  if (!hasData) {
    // Existing V1.5 devices get a Default profile without touching saved schedules.
    String error;
    if (!saveProfiles(profiles, profileCount, activeProfileId, error)) {
      Serial.printf("[Profiles] WARNING: Default was not persisted: %s\n", error.c_str());
      return false;
    }
    return true;
  }

  JsonDocument doc;
  if (deserializeJson(doc, saved) || !doc["profiles"].is<JsonArray>() ||
      !doc["active_profile_id"].is<int>()) {
    Serial.println("[Profiles] WARNING: Invalid saved profiles. Flash not overwritten.");
    return false;
  }

  ScheduleProfile candidates[MAX_PROFILES];
  size_t count = 0;
  for (JsonVariantConst entry : doc["profiles"].as<JsonArrayConst>()) {
    if (!entry.is<JsonObjectConst>() || count >= MAX_PROFILES) {
      Serial.println("[Profiles] WARNING: Invalid saved profile array");
      return false;
    }
    ScheduleProfile next;
    String error;
    if (!applyProfileFields(entry.as<JsonObjectConst>(), next, true, error)) {
      Serial.printf("[Profiles] WARNING: %s\n", error.c_str());
      return false;
    }
    for (size_t j = 0; j < count; ++j) {
      if (candidates[j].id == next.id) return false;
    }
    candidates[count++] = next;
  }
  int active = doc["active_profile_id"].as<int>();
  bool hasDefault = false, validActive = false;
  for (size_t i = 0; i < count; ++i) {
    if (candidates[i].id == DEFAULT_PROFILE_ID) hasDefault = true;
    if (candidates[i].id == active && candidates[i].enabled) validActive = true;
  }
  if (!count || !hasDefault || !validActive) {
    Serial.println("[Profiles] WARNING: Missing default/active profile. Flash not overwritten.");
    return false;
  }
  for (size_t i = 0; i < count; ++i) profiles[i] = candidates[i];
  profileCount = count;
  activeProfileId = active;
  return true;
}
