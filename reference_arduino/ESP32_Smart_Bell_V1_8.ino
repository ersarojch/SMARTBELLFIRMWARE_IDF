#include <Arduino.h>
#include <Wire.h>
#include <RTClib.h>

#include "BellConfig.h"
#include "BellStorage.h"
#include "BellProfiles.h"
#include "BellHolidays.h"
#include "BellScheduler.h"
#include "BellCommands.h"
#include "BellBLE.h"
#include "BellSecurity.h"

// ESP32 SMART BELL V1.8
// Compatible BLE JSON + schedules + persistent profiles + holidays/vacations.
// Serial JSON and BLE JSON call the same command handler.
RTC_DS3231 rtc;
BellSchedule schedules[MAX_SCHEDULES];
size_t scheduleCount = 0;
bool rtcReady = false;

void setup() {
  Serial.begin(115200);
  delay(500);
  pinMode(LED_PIN, OUTPUT);
  digitalWrite(LED_PIN, LOW);
  pinMode(RELAY_PIN, OUTPUT);
  digitalWrite(RELAY_PIN, HIGH);
   pinMode(Buzzer_PIN, OUTPUT);
  digitalWrite(Buzzer_PIN, LOW);
  Wire.begin(RTC_SDA, RTC_SCL);

  Serial.println("\n=== ESP32 SMART BELL V1.8 ===");
  if (!rtc.begin()) {
    Serial.println("ERROR: DS3231 RTC not found. Check SDA=21, SCL=22, power.");
    while (true) delay(1000);
  }
  rtcReady = !rtc.lostPower() && rtc.now().isValid();
  if (!rtcReady) Serial.println("WARNING: RTC invalid, send SYNC_RTC.");

  bool profilesLoaded = loadProfiles();   // must precede schedules
  bool holidaysLoaded = loadHolidays();
  bool schedulesLoaded = loadSchedules();  // legacy V1.5 schedules default to profile 1
  Serial.printf("NVS load profiles:%s (%u), holidays:%s (%u), schedules:%s (%u)\n",
                profilesLoaded ? "OK" : "WARNING", (unsigned)profileCount,
                holidaysLoaded ? "OK" : "WARNING", (unsigned)holidayCount,
                schedulesLoaded ? "OK" : "WARNING", (unsigned)scheduleCount);
  Serial.printf("Active Profile: %d\n", activeProfileId);

  bellSecurityBegin(); // Load PIN and initialize GPIO25 reset button
  schedulerBegin();
  bleBegin(); // BLE library, GATT and bonding security
  Serial.println("Serial Monitor: 115200 baud, Newline");
  Serial.println("Commands: GET_PROFILES, GET_HOLIDAYS, GET_SCHEDULES, GET_TIME, ...");
}

void loop() {
  pollSerialCommands();
  schedulerTick();
  bleTick();
  bellSecurityTick(); // 10-second recovery/reset and deferred PIN-change reboot
}
