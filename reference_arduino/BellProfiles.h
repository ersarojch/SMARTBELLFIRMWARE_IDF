#pragma once
#include "BellConfig.h"
#include <ArduinoJson.h>

struct ScheduleProfile {
  int id = 0;
  char name[25] = "Profile";
  char description[65] = "";
  bool enabled = true;
};

extern ScheduleProfile profiles[MAX_PROFILES];
extern size_t profileCount;
extern int activeProfileId;

bool loadProfiles();
bool saveProfiles(const ScheduleProfile *entries, size_t count,
                  int activeId, String &error);
bool applyProfileFields(JsonObjectConst src, ScheduleProfile &entry,
                        bool creating, String &error);
int findProfile(int id);
bool profileIsActiveAndEnabled(int id);
void writeProfileJson(JsonObject dst, const ScheduleProfile &entry);
