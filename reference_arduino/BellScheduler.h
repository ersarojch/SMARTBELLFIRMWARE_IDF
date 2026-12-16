#pragma once
#include "BellConfig.h"

void schedulerBegin();
void schedulerTick();
void schedulerScheduleChanged(int id);
void schedulerClockChanged();
void schedulerRulesChanged();
bool startManualBell(uint32_t durationMs);
void stopAllBells();
bool isBellRinging();
