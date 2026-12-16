#include "BellCommands.h"
#include "BellBLE.h"
#include "BellSecurity.h"

#include <Arduino.h>
#include <BLEDevice.h>
#include <BLEServer.h>
#include <BLEUtils.h>
#include <BLE2902.h>
#include <BLESecurity.h>
#include <ArduinoJson.h>
#if !defined(CONFIG_BLUEDROID_ENABLED)
#error "Smart Bell V1.8 targets classic ESP32 Dev Module with Bluedroid BLE (Arduino ESP32 core 3.3.4)."
#endif
#include <esp_gap_ble_api.h>
#include <esp_err.h>
#include <cstdlib>
#include <freertos/FreeRTOS.h>
#include <freertos/queue.h>

// Secure BLE firmware for classic ESP32 Dev Module / Arduino core 3.3.4.
// Retains V1.7 JSON command system and incoming/outgoing chunk transfers.
// All BLE command writes require MITM-authenticated pairing.
// CHANGE_PIN / GET_SECURITY_STATUS are BLE-ONLY commands.

#define BLE_DEVICE_NAME "SmartBell-01"
#define SERVICE_UUID "28a5d000-7caa-4c1f-9227-7a4e09bd0001"
#define STATUS_UUID  "28a5d000-7caa-4c1f-9227-7a4e09bd0002"
#define RX_UUID      "28a5d000-7caa-4c1f-9227-7a4e09bd0003"
#define TX_UUID      "28a5d000-7caa-4c1f-9227-7a4e09bd0004"

static volatile bool deviceConnected = false;
static volatile bool deviceAuthenticated = false;
static bool previouslyAuthenticated = false;
static bool previousConnected = false;
static bool restartAdvertising = false;
static unsigned long disconnectTime = 0;
static BLECharacteristic *txCharacteristic = nullptr;

struct BleCommand { char json[256]; };
static QueueHandle_t bleCommandQueue = nullptr;

// Incoming JSON: @BEGIN -> JSON chunks -> @END
static String bleJsonBuffer = "";
static bool receivingMultipart = false;
static unsigned long lastChunkTime = 0;
static constexpr size_t MAX_BLE_JSON = 3500;
static constexpr unsigned long BLE_TIMEOUT = 30000;

// Outgoing response: @START:n -> @NEXT/@DATA:seq:payload -> @DONE
static String bleTxBuffer = "";
static size_t bleTxOffset = 0;
static unsigned int bleTxSequence = 0;
static unsigned long bleTxLastActivity = 0;
static constexpr size_t MAX_BLE_RESPONSE = 12000;
static constexpr unsigned long BLE_TX_TIMEOUT = 120000; // 2-minute manual nRF test

static void resetTransfers() {
  bleJsonBuffer = "";
  receivingMultipart = false;
  bleTxBuffer = "";
  bleTxOffset = 0;
  bleTxSequence = 0;
}

static size_t getBLEChunkSize() {
  BLEServer *server = BLEDevice::getServer();
  if (!deviceConnected || server == nullptr) return 20;
  uint16_t mtu = server->getPeerMTU(server->getConnId());
  if (mtu < 23) mtu = 23;
  size_t available = mtu - 3;
  return available < 100 ? available : 100;
}

static void sendBLEText(const String &message) {
  if (!deviceConnected || !deviceAuthenticated || txCharacteristic == nullptr) return;
  if (message.length() > getBLEChunkSize()) {
    Serial.println("[BLE] ERROR: notification exceeds negotiated MTU");
    return;
  }
  txCharacteristic->setValue(message);
  txCharacteristic->notify();
}

static void startBLETransfer(const String &response) {
  bleTxBuffer = "";
  bleTxOffset = 0;
  bleTxSequence = 0;
  if (response.length() <= getBLEChunkSize()) {
    sendBLEText(response);
    return;
  }
  if (response.length() > MAX_BLE_RESPONSE) {
    sendBLEText("@ERROR:TOO_LARGE");
    return;
  }
  bleTxBuffer = response;
  if (bleTxBuffer.length() != response.length()) {
    bleTxBuffer = "";
    sendBLEText("@ERROR:MEMORY");
    return;
  }
  bleTxLastActivity = millis();
  sendBLEText("@START:" + String(bleTxBuffer.length()));
  Serial.printf("[BLE] Large response prepared: %u bytes\n",
                (unsigned)bleTxBuffer.length());
}

static void sendNextBLEChunk() {
  if (!bleTxBuffer.length()) {
    sendBLEText("@ERROR:NO_RESPONSE");
    return;
  }
  if (bleTxOffset >= bleTxBuffer.length()) {
    sendBLEText("@DONE");
    bleTxBuffer = "";
    bleTxOffset = 0;
    bleTxSequence = 0;
    Serial.println("[BLE] Transfer completed");
    return;
  }
  String prefix = "@DATA:" + String(bleTxSequence + 1) + ":";
  size_t available = getBLEChunkSize();
  if (available <= prefix.length()) {
    sendBLEText("@ERROR:MTU");
    return;
  }
  size_t remaining = bleTxBuffer.length() - bleTxOffset;
  size_t capacity = available - prefix.length();
  size_t count = remaining < capacity ? remaining : capacity;
  String chunk = prefix + bleTxBuffer.substring(bleTxOffset, bleTxOffset + count);
  sendBLEText(chunk);
  bleTxOffset += count;
  ++bleTxSequence;
  bleTxLastActivity = millis();
  Serial.printf("[BLE] Chunk %u sent: %u/%u bytes\n", bleTxSequence,
                (unsigned)bleTxOffset, (unsigned)bleTxBuffer.length());
}

// Called only during startup, before the GATT service starts advertising.
// Removing bonds is asynchronous; verify the bond table is empty before
// committing a newly staged passkey. NVS schedule keys are never touched.
static bool clearBondedDevices() {
  int count = esp_ble_get_bond_device_num();
  if (count < 0) {
    Serial.println("[SECURITY] ERROR: Cannot query BLE bond list");
    return false;
  }
  if (count == 0) return true;

  esp_ble_bond_dev_t *devices = static_cast<esp_ble_bond_dev_t *>(
      malloc(sizeof(esp_ble_bond_dev_t) * size_t(count)));
  if (!devices) {
    Serial.println("[SECURITY] ERROR: Bond list allocation failed");
    return false;
  }
  int found = count;
  esp_err_t result = esp_ble_get_bond_device_list(&found, devices);
  bool ok = result == ESP_OK;
  if (ok) {
    for (int i = 0; i < found; ++i) {
      if (esp_ble_remove_bond_device(devices[i].bd_addr) != ESP_OK) {
        ok = false;
      }
    }
  }
  free(devices);
  if (!ok) return false;

  unsigned long started = millis();
  while (millis() - started < 5000UL) {
    if (esp_ble_get_bond_device_num() == 0) {
      Serial.println("[SECURITY] Old bonded phones cleared");
      return true;
    }
    delay(50);
  }
  Serial.println("[SECURITY] ERROR: Clearing Bluetooth bonds timed out");
  return false;
}

class BellAuthCallbacks : public BLESecurityCallbacks {
 public:
  void onAuthenticationComplete(esp_ble_auth_cmpl_t result) override {
    // PIN-authenticated (MITM) links only. A Just-Works link is not enough.
    bool mitm = (result.auth_mode & ESP_LE_AUTH_REQ_MITM) != 0;
    deviceAuthenticated = result.success && mitm;
    if (deviceAuthenticated)
      Serial.println("[SECURITY] Encrypted, authenticated BLE pairing established");
    else
      Serial.println("[SECURITY] Pairing rejected / not MITM-authenticated");
  }

  bool onSecurityRequest() override { return true; }
  // Deliberately do not print/display the PIN in Serial output.
};

class BellServerCallbacks : public BLEServerCallbacks {
  void onConnect(BLEServer *server) override {
    deviceAuthenticated = false;
    deviceConnected = true;
  }
  void onDisconnect(BLEServer *server) override {
    deviceAuthenticated = false;
    deviceConnected = false;
  }
};

class BellReceiveCallbacks : public BLECharacteristicCallbacks {
  void onWrite(BLECharacteristic *characteristic) override {
    String incoming = characteristic->getValue();
    if (incoming.length() == 0) return;
    BleCommand command = {};
    if (incoming.length() >= sizeof(command.json)) {
      Serial.println("[BLE] ERROR: incoming chunk exceeds 255 bytes");
      return;
    }
    incoming.toCharArray(command.json, sizeof(command.json));
    if (bleCommandQueue &&
        xQueueSend(bleCommandQueue, &command, 0) == pdTRUE) {
      Serial.println("[BLE] Command queued");
    } else {
      Serial.println("[BLE] ERROR: command queue full");
    }
  }
};

void bleBegin() {
  if (bleCommandQueue == nullptr)
    bleCommandQueue = xQueueCreate(4, sizeof(BleCommand));
  if (bleCommandQueue == nullptr) {
    Serial.println("[BLE] ERROR: queue creation failed");
    return;
  }
  if (!bellSecurityStorageReady()) {
    Serial.println("[SECURITY] ERROR: BLE disabled because PIN storage is not ready");
    return;
  }
  BLEDevice::init(BLE_DEVICE_NAME);
  BLEDevice::setMTU(247);

  // If a PIN change/recovery was staged, FIRST purge all existing bonds.
  // Fail closed: if a purge fails, do not advertise or allow BLE commands.
  if (bellSecurityHasPendingPin()) {
    Serial.println("[SECURITY] Applying staged PIN and revoking older pairings");
    if (!clearBondedDevices() || !bellSecurityCommitPendingPin()) {
      Serial.println("[SECURITY] ERROR: BLE disabled until staged PIN is committed");
      return;
    }
  }

  // Static numeric passkey entered on Android's native pairing prompt.
  BLESecurity *security = new BLESecurity();
  security->setPassKey(true, bellSecurityGetPin());
  security->setCapability(ESP_IO_CAP_OUT);
  security->setAuthenticationMode(true, true, true);  // bond, MITM, Secure Connections
  security->setKeySize(16);
  BLEDevice::setSecurityCallbacks(new BellAuthCallbacks());

  BLEServer *server = BLEDevice::createServer();
  server->setCallbacks(new BellServerCallbacks());
  BLEService *service = server->createService(SERVICE_UUID);

  BLECharacteristic *status = service->createCharacteristic(
      STATUS_UUID, BLECharacteristic::PROPERTY_READ);
  status->setValue("SmartBell V1.8 Secure");

  BLECharacteristic *rx = service->createCharacteristic(
      RX_UUID, BLECharacteristic::PROPERTY_WRITE |
                   BLECharacteristic::PROPERTY_WRITE_AUTHEN);
  rx->setAccessPermissions(ESP_GATT_PERM_WRITE_ENC_MITM);
  rx->setCallbacks(new BellReceiveCallbacks());

  txCharacteristic = service->createCharacteristic(
      TX_UUID, BLECharacteristic::PROPERTY_READ |
               BLECharacteristic::PROPERTY_READ_AUTHEN |
               BLECharacteristic::PROPERTY_NOTIFY);
  txCharacteristic->setAccessPermissions(ESP_GATT_PERM_READ_ENC_MITM);
  txCharacteristic->addDescriptor(new BLE2902());
  txCharacteristic->setValue("{\"status\":\"ready\"}");

  service->start();
  BLEAdvertising *advertising = BLEDevice::getAdvertising();
  advertising->addServiceUUID(SERVICE_UUID);
  advertising->setScanResponse(true);
  BLEDevice::startAdvertising();
  Serial.println("[BLE] SmartBell-01 V1.8 advertising with authenticated pairing");
}

void bleTick() {
  if (deviceConnected != previousConnected) {
    if (deviceConnected) {
      Serial.println("[BLE] Phone Connected!");
      restartAdvertising = false;
    } else {
      Serial.println("[BLE] Phone Disconnected!");
      disconnectTime = millis();
      restartAdvertising = true;
      deviceAuthenticated = false;
      resetTransfers();
      if (bleCommandQueue) xQueueReset(bleCommandQueue);
    }
    previousConnected = deviceConnected;
  }
  if (deviceAuthenticated != previouslyAuthenticated) {
    previouslyAuthenticated = deviceAuthenticated;
    Serial.println(deviceAuthenticated ? "[BLE] Secured link ready" :
                                          "[BLE] Secured link no longer available");
  }
  if (restartAdvertising && !deviceConnected &&
      millis() - disconnectTime >= 300) {
    BLEDevice::startAdvertising();
    restartAdvertising = false;
    Serial.println("[BLE] Advertising Restarted");
  }

  if (receivingMultipart && millis() - lastChunkTime > BLE_TIMEOUT) {
    receivingMultipart = false;
    bleJsonBuffer = "";
    Serial.println("[BLE] Incoming transfer timeout");
  }
  if (bleTxBuffer.length() > 0 &&
      millis() - bleTxLastActivity > BLE_TX_TIMEOUT) {
    bleTxBuffer = "";
    bleTxOffset = 0;
    bleTxSequence = 0;
    Serial.println("[BLE] Outgoing transfer timeout");
  }

  BleCommand command = {};
  if (!bleCommandQueue || xQueueReceive(bleCommandQueue, &command, 0) != pdTRUE)
    return;

  // GATT enforces MITM protection on RX; this is additional defense.
  if (!deviceConnected || !deviceAuthenticated) {
    Serial.println("[SECURITY] Rejected command on unauthenticated BLE link");
    return;
  }

  String incoming(command.json);
  String control(incoming);
  control.trim();

  if (bellSecurityRestartPending() && control != "@NEXT") {
    sendBLEText("@ERROR:RESTARTING");
    return;
  }

  if (control == "@NEXT") {
    if (receivingMultipart) {
      sendBLEText("@ERROR:RX_IN_PROGRESS");
      return;
    }
    sendNextBLEChunk();
    return;
  }
  if (control == "@CANCEL") {
    resetTransfers();
    Serial.println("[BLE] Transfers cancelled");
    return;
  }
  if (bleTxBuffer.length() > 0) {
    sendBLEText("@ERROR:TX_BUSY");
    return;
  }
  if (control == "@BEGIN") {
    bleJsonBuffer = "";
    if (!bleJsonBuffer.reserve(MAX_BLE_JSON)) {
      receivingMultipart = false;
      sendBLEText("@ERROR:MEMORY");
      return;
    }
    receivingMultipart = true;
    lastChunkTime = millis();
    Serial.println("[BLE] Multipart transfer started");
    return;
  }
  if (receivingMultipart) {
    if (control == "@END") {
      receivingMultipart = false;
      incoming = bleJsonBuffer;
      bleJsonBuffer = "";
      if (incoming.length() == 0) {
        sendBLEText("@ERROR:EMPTY_JSON");
        return;
      }
      Serial.printf("[BLE] Complete JSON received: %u bytes\n",
                    (unsigned)incoming.length());
    } else {
      if (bleJsonBuffer.length() + incoming.length() > MAX_BLE_JSON) {
        receivingMultipart = false;
        bleJsonBuffer = "";
        sendBLEText("@ERROR:RX_TOO_LARGE");
        return;
      }
      bleJsonBuffer += incoming;
      lastChunkTime = millis();
      return;
    }
  } else if (control == "@END") {
    sendBLEText("@ERROR:NO_RX_TRANSFER");
    return;
  }

  // Never print CHANGE_PIN requests: they contain password material.
  // The security commands are handled separately from ordinary UART commands.
  JsonDocument receivedJson;
  String receivedCmd;
  if (!deserializeJson(receivedJson, incoming) && receivedJson.is<JsonObject>()) {
    receivedCmd = receivedJson["cmd"].as<String>();
  }

  String response;
  if (receivedCmd == "CHANGE_PIN" || receivedCmd == "GET_SECURITY_STATUS") {
    response = bellSecurityHandleCommand(incoming);
    Serial.println("[SECURITY] Security command processed (request hidden)");
  } else if (bellSecurityPinChangeRequired() &&
             receivedCmd != "GET_TIME") {
    // Default pairing PIN grants only basic diagnostics until changed.
    response = "{\"status\":\"error\",\"cmd\":\"SECURITY\",\"message\":\"Change default pairing PIN first\"}";
  } else {
    Serial.println("[BLE] Processing command:");
    Serial.println(receivedCmd);
    response = handleJsonCommand(incoming);
  }
  Serial.println("[BLE] JSON response:");
  Serial.println(response);
  startBLETransfer(response);
}
