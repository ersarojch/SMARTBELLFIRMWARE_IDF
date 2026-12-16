#include "BellScheduler.h"
#include "BellStorage.h"
#include "BellProfiles.h"
#include "BellHolidays.h"

static bool bellActive = false;
static int activeBellID = -1;
static uint32_t activeBellStart = 0;
static uint32_t activeBellDuration = 0;
static uint32_t lastBellEnd = 0;
static uint32_t previousCheck = 0;
static uint32_t previousLog = 0;

static bool scheduledToday(const BellSchedule &bell, const DateTime &now) {
  if (bell.type == ScheduleType::WEEKLY) {
    return (bell.daysMask & (1 << now.dayOfTheWeek())) != 0;
  }
  uint32_t today = dateKey(now);
  for (uint8_t i = 0; i < bell.dateCount; ++i) {
    if (bell.dates[i] == today) return true;
  }
  return false;
}

static bool matchesCurrentMinute(const BellSchedule &bell, const DateTime &now) {
  return bell.enabled && profileIsActiveAndEnabled(bell.profileId) &&
         !isHolidayDate(dateKey(now)) &&
         bell.hour == now.hour() &&
         bell.minute == now.minute() && scheduledToday(bell, now);
}

static void startBell(int id, uint32_t durationMs) {
  digitalWrite(LED_PIN, HIGH);
  digitalWrite(RELAY_PIN, LOW);
  digitalWrite(Buzzer_PIN, HIGH);
  bellActive = true;
  activeBellID = id;
  activeBellStart = millis();
  activeBellDuration = durationMs;
  if (id < 0) Serial.printf("Manual bell ON for %lu ms\n", (unsigned long)durationMs);
  else Serial.printf("Bell %d RINGING for %lu ms\n", id, (unsigned long)durationMs);
}

bool isBellRinging() { return bellActive; }

bool startManualBell(uint32_t durationMs) {
  if (bellActive || durationMs < MIN_RING_MS || durationMs > MAX_RING_MS) return false;
  startBell(-1, durationMs);
  return true;
}

void stopAllBells() {
  digitalWrite(LED_PIN, LOW);
  digitalWrite(RELAY_PIN, HIGH);
  digitalWrite(Buzzer_PIN, LOW);
  bellActive = false;
  activeBellID = -1;
  lastBellEnd = millis();
  for (size_t i = 0; i < scheduleCount; ++i) schedules[i].pending = false;
}

// Do not replay a bell if ESP32 boots during that exact scheduled minute.
void schedulerBegin() {
  if (!rtcReady) return;
  schedulerClockChanged();
}

void schedulerClockChanged() {
  if (!rtcReady) return;
  DateTime now = rtc.now();
  uint32_t today = dateKey(now);
  for (size_t i = 0; i < scheduleCount; ++i) {
    schedules[i].pending = false;
    schedules[i].lastRingDate = matchesCurrentMinute(schedules[i], now) ? today : 0;
  }
  previousCheck = millis();
}

// Call after adding/editing a schedule, to avoid an unexpected immediate ring
// if a user enters the current minute as its time.
void schedulerScheduleChanged(int id) {
  if (!rtcReady) return;
  DateTime now = rtc.now();
  for (size_t i = 0; i < scheduleCount; ++i) {
    if (schedules[i].id != id) continue;
    schedules[i].pending = false;
    schedules[i].lastRingDate = matchesCurrentMinute(schedules[i], now) ? dateKey(now) : 0;
    break;
  }
}

// Call after changing active profile or holiday rules. Scheduled ringing
// and pending bells are stopped, but an ongoing manual TEST_BELL is preserved.
void schedulerRulesChanged() {
  if (bellActive && activeBellID >= 0) {
    digitalWrite(LED_PIN, LOW);
    digitalWrite(RELAY_PIN, HIGH);
    digitalWrite(Buzzer_PIN, LOW);
    bellActive = false;
    activeBellID = -1;
    lastBellEnd = millis();
    Serial.println("Scheduled bell stopped because timetable rules changed");
  }
  for (size_t i = 0; i < scheduleCount; ++i) schedules[i].pending = false;
  if (rtcReady) {
    schedulerClockChanged();
    // Prevent newly activated schedules from firing in the same minute
    // when a profile or holiday setting is changed at the scheduled time.
    DateTime now = rtc.now();
    for (size_t i = 0; i < scheduleCount; ++i) {
      if (schedules[i].hour == now.hour() && schedules[i].minute == now.minute() &&
          scheduledToday(schedules[i], now)) {
        schedules[i].lastRingDate = dateKey(now);
      }
    }
  }
}

void schedulerTick() {
  uint32_t nowMs = millis();
  if (bellActive && nowMs - activeBellStart >= activeBellDuration) {
    digitalWrite(LED_PIN, LOW);
    digitalWrite(RELAY_PIN, HIGH);
    digitalWrite(Buzzer_PIN, LOW);
    if (activeBellID < 0) Serial.println("Manual bell STOPPED");
    else Serial.printf("Bell %d STOPPED\n", activeBellID);
    bellActive = false;
    activeBellID = -1;
    lastBellEnd = nowMs;
  }

  if (rtcReady && nowMs - previousCheck >= 250) {
    previousCheck = nowMs;
    DateTime now = rtc.now();
    uint32_t today = dateKey(now);
    for (size_t i = 0; i < scheduleCount; ++i) {
      BellSchedule &bell = schedules[i];
      if (matchesCurrentMinute(bell, now) && bell.lastRingDate != today) {
        bell.lastRingDate = today;
        bell.pending = true;
        Serial.printf("Bell %d (%s) queued for %02d:%02d\n",
                      bell.id, bell.name, bell.hour, bell.minute);
      }
    }

    // Reduced logging compared with V1.3, to keep Serial commands readable.
    if (nowMs - previousLog >= 5000) {
      previousLog = nowMs;
      Serial.printf("RTC: %04d-%02d-%02d %02d:%02d:%02d\n",
                    now.year(), now.month(), now.day(),
                    now.hour(), now.minute(), now.second());
    }
  }

  if (bellActive || nowMs - lastBellEnd < 500) return;
  for (size_t i = 0; i < scheduleCount; ++i) {
    if (!schedules[i].pending) continue;
    schedules[i].pending = false;
    // If schedule was disabled between queuing and ringing, skip it.
    if (!schedules[i].enabled || !profileIsActiveAndEnabled(schedules[i].profileId)) continue;
    if (!rtcReady || isHolidayDate(dateKey(rtc.now()))) continue;
    startBell(schedules[i].id, schedules[i].duration);
    return; // Keep same-time bells sequential.
  }
}
