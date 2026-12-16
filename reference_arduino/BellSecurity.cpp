#include "BellSecurity.h"
#include <ArduinoJson.h>
#include <Preferences.h>

// NVS namespace: bellsec (independent from smartbell/list|profiles|holidays)
// pairpin: currently active pairing PIN
// pending: next PIN to activate after clearing BLE bonding keys
// needchg: require PIN change after first boot / physical recovery
static uint32_t activePin = DEFAULT_PAIRING_PIN;
static uint32_t pendingPin = 0;
static bool requirePinChange = true;
static bool securityStorageReady = false;

static bool pressStarted = false;
static bool resetTriggered = false;
static unsigned long pressStartMs = 0;
static bool restarting = false;
static unsigned long rebootAtMs = 0;
static constexpr unsigned long HOLD_MS = 10000;
static constexpr unsigned long DEBOUNCE_MS = 50;

static bool validPin(uint32_t pin) { return pin >= 100000 && pin <= 999999; }

static bool parsePin(const char *text, uint32_t &pin) {
  if (text == nullptr || strlen(text) != 6) return false;
  pin = 0;
  for (int i = 0; i < 6; ++i) {
    if (text[i] < '0' || text[i] > '9') return false;
    pin = pin * 10 + uint32_t(text[i] - '0');
  }
  return validPin(pin);
}

static String securityReply(const char *status, const char *cmd,
                            const char *message = nullptr) {
  JsonDocument response;
  response["status"] = status;
  response["cmd"] = cmd;
  if (message != nullptr) response["message"] = message;
  String result;
  serializeJson(response, result);
  return result;
}

static bool stagePin(uint32_t requestedPin, bool needsChange) {
  if (!securityStorageReady || !validPin(requestedPin)) return false;
  Preferences prefs;
  if (!prefs.begin("bellsec", false)) return false;
  // Write pending value first, so interrupted updates can be retried on boot.
  bool pinSaved = prefs.putUInt("pending", requestedPin) == sizeof(uint32_t);
  bool changeSaved = pinSaved && prefs.putBool("needchg", needsChange) == 1;
  prefs.end();
  if (!pinSaved || !changeSaved) return false;
  pendingPin = requestedPin;
  requirePinChange = needsChange;
  return true;
}

static void requestRestart(unsigned long ms) {
  restarting = true;
  rebootAtMs = millis() + ms;
}

void bellSecurityBegin() {
  pinMode(PAIR_RESET_PIN, INPUT_PULLUP);
  Serial.println("[SECURITY] Reset button GPIO25 initialized (LOW = pressed)");
  Preferences prefs;
  if (!prefs.begin("bellsec", false)) {
    securityStorageReady = false;
    Serial.println("[SECURITY] ERROR: Cannot access NVS, secure BLE will not start");
    return;
  }
  securityStorageReady = true;
  bool firstBoot = !prefs.isKey("pairpin");
  uint32_t storedPin = prefs.getUInt("pairpin", 0);
  bool invalidStoredPin = !validPin(storedPin);
  if (invalidStoredPin) {
    storedPin = DEFAULT_PAIRING_PIN;
    if (prefs.putUInt("pairpin", storedPin) != sizeof(uint32_t)) {
      securityStorageReady = false;
      Serial.println("[SECURITY] ERROR: Unable to store initial PIN");
    }
  }
  activePin = storedPin;
  // Migration from the previously tested PIN-storage-only sketch:
  // pairpin=123456 may already exist, but needchg was not yet created.
  // Treat an unchanged default PIN as first-use until explicitly changed.
  bool hasChangeFlag = prefs.isKey("needchg");
  requirePinChange = prefs.getBool("needchg", storedPin == DEFAULT_PAIRING_PIN);
  if (firstBoot || invalidStoredPin || (!hasChangeFlag && storedPin == DEFAULT_PAIRING_PIN)) {
    requirePinChange = true;
    if (prefs.putBool("needchg", true) != 1) {
      securityStorageReady = false;
    }
  }
  pendingPin = prefs.getUInt("pending", 0);
  if (pendingPin != 0 && !validPin(pendingPin)) {
    securityStorageReady = false;
    Serial.println("[SECURITY] ERROR: Invalid pending NVS PIN, BLE locked");
  }
  prefs.end();
  if (securityStorageReady) {
    Serial.println(pendingPin ? "[SECURITY] Staged PIN detected; bonds must be cleared" :
                                "[SECURITY] Pairing PIN loaded from NVS");
    Serial.printf("[SECURITY] PIN change required: %s\n", requirePinChange ? "yes" : "no");
  }
}

bool bellSecurityStorageReady() { return securityStorageReady; }

uint32_t bellSecurityGetPin() {
  return pendingPin != 0 ? pendingPin : activePin;
}
bool bellSecurityPinChangeRequired() { return requirePinChange; }
bool bellSecurityHasPendingPin() { return pendingPin != 0; }
bool bellSecurityRestartPending() { return restarting; }

bool bellSecurityCommitPendingPin() {
  if (!securityStorageReady || pendingPin == 0) return false;
  Preferences prefs;
  if (!prefs.begin("bellsec", false)) return false;
  // If power is lost after writing pairpin but before removing pending,
  // next boot repeats bond clearing harmlessly.
  bool saved = prefs.putUInt("pairpin", pendingPin) == sizeof(uint32_t);
  bool cleared = saved && prefs.remove("pending");
  prefs.end();
  if (!saved || !cleared) return false;
  activePin = pendingPin;
  pendingPin = 0;
  Serial.println("[SECURITY] Pairing PIN committed; old bonds invalidated");
  return true;
}

// The authenticated BLE command handler invokes this, NOT the Serial handler.
String bellSecurityHandleCommand(const String &json) {
  JsonDocument doc;
  if (deserializeJson(doc, json) || !doc.is<JsonObject>())
    return securityReply("error", "UNKNOWN", "Invalid security JSON");
  const char *cmd = doc["cmd"] | "";

  if (!strcmp(cmd, "GET_SECURITY_STATUS")) {
    JsonDocument response;
    response["status"] = "success";
    response["cmd"] = "GET_SECURITY_STATUS";
    response["pin_change_required"] = requirePinChange;
    response["reset_gpio"] = PAIR_RESET_PIN;
    // Do not return the current PIN or any bonding keys.
    String out;
    serializeJson(response, out);
    return out;
  }
  if (strcmp(cmd, "CHANGE_PIN") != 0)
    return securityReply("error", "UNKNOWN", "Unknown security command");
  if (!securityStorageReady)
    return securityReply("error", "CHANGE_PIN", "Security NVS unavailable");
  if (restarting || pendingPin)
    return securityReply("error", "CHANGE_PIN", "Reboot already scheduled");

  if (!doc["current_pin"].is<const char *>() ||
      !doc["new_pin"].is<const char *>())
    return securityReply("error", "CHANGE_PIN", "Use 6-digit PIN strings");

  uint32_t current = 0;
  uint32_t requested = 0;
  if (!parsePin(doc["current_pin"].as<const char *>(), current) ||
      !parsePin(doc["new_pin"].as<const char *>(), requested))
    return securityReply("error", "CHANGE_PIN", "Invalid six-digit PIN");
  if (current != activePin)
    return securityReply("error", "CHANGE_PIN", "Current PIN incorrect");
  if (requested == activePin)
    return securityReply("error", "CHANGE_PIN", "New PIN must differ");
  if (requested == DEFAULT_PAIRING_PIN)
    return securityReply("error", "CHANGE_PIN", "Choose a non-default PIN");

  if (!stagePin(requested, false))
    return securityReply("error", "CHANGE_PIN", "Unable to stage PIN in flash");

  // Reboot after caller has sent acknowledgment over BLE. BLE startup will
  // revoke old bonds BEFORE advertising with the new passkey.
  requestRestart(6000);
  Serial.println("[SECURITY] PIN change staged; reboot scheduled (secrets hidden)");
  return securityReply("success", "CHANGE_PIN", "PIN staged; rebooting");
}

void bellSecurityTick() {
  if (restarting) {
    if (int32_t(millis() - rebootAtMs) >= 0) {
      Serial.println("[SECURITY] Restarting to apply pairing PIN / clear bonds");
      Serial.flush();
      delay(100);
      ESP.restart();
    }
    return;
  }

  bool pressed = (digitalRead(PAIR_RESET_PIN) == LOW);
  if (pressed && !pressStarted) {
    pressStarted = true;
    pressStartMs = millis();
    resetTriggered = false;
    Serial.println("[SECURITY] Reset button pressed");
  }
  if (pressed && pressStarted && !resetTriggered &&
      millis() - pressStartMs >= HOLD_MS + DEBOUNCE_MS) {
    resetTriggered = true;
    if (stagePin(DEFAULT_PAIRING_PIN, true)) {
      Serial.println("[SECURITY] 10-second hold: restoring default pairing PIN on restart");
      Serial.println("[SECURITY] Schedules/profiles/holidays NOT erased");
      requestRestart(400);
    } else {
      Serial.println("[SECURITY] ERROR: Unable to stage default PIN");
    }
  }
  if (!pressed && pressStarted) {
    pressStarted = false;
    Serial.println("[SECURITY] Reset button released");
  }
}
