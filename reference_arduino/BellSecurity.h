#pragma once
#include <Arduino.h>

// PIN security belongs to the ESP32, never to the Flutter application.
// Pairing PIN, staged PIN changes and forced-change state live in NVS "bellsec".
static constexpr uint8_t PAIR_RESET_PIN = 4;
static constexpr uint32_t DEFAULT_PAIRING_PIN = 123456;

void bellSecurityBegin();             // Load NVS PIN, setup GPIO25 input pull-up
void bellSecurityTick();              // Detect 10-second press; perform deferred restart
uint32_t bellSecurityGetPin();        // Current/staged passkey used for BLE boot
bool bellSecurityStorageReady();   // False => BLE must stay disabled
bool bellSecurityPinChangeRequired(); // True for first boot and after button recovery
bool bellSecurityHasPendingPin();     // Pending update must clear old bonds before BLE advertising
bool bellSecurityCommitPendingPin();  // Called by BLE after successful bond clearing
bool bellSecurityRestartPending();

// BLE-only management. Never send PINs in plain UART logs.
// CHANGE_PIN requires current_pin and new_pin as 6-digit strings.
String bellSecurityHandleCommand(const String &json);
