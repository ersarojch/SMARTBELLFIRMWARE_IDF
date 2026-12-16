#pragma once
#include <Arduino.h>
#include <ArduinoJson.h>

// Isolates profile and holiday command handling from existing bell commands.
bool isManagementCommand(const String &cmd);
String handleManagementCommand(const String &cmd, JsonObjectConst request);
