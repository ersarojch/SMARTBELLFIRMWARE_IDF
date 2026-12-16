#pragma once
#include <Arduino.h>

// Returns a JSON result, making this reusable from a future BLE characteristic.
String handleJsonCommand(const String &jsonLine);
void pollSerialCommands();
