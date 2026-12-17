#pragma once

#include "bell_profiles.h"

// Profile and schedule models share one lock. The caller holds it for every
// _locked operation. Never acquire the scheduler or RTC lock from this region.
bool bell_timetable_lock(void);
void bell_timetable_unlock(void);
int32_t bell_profiles_active_id_locked(void);
bool bell_profiles_has_id_locked(int32_t id);
bool bell_profiles_storage_stable_locked(void);

#ifdef CONFIG_SMARTBELL_PROFILE_SCHEDULING
const bell_profile_t *bell_profiles_find_locked(int32_t id);
int32_t bell_profiles_default_id_locked(void);
bool bell_profiles_uses_explicit_schedule_scope_locked(void);
void bell_profiles_register_activation_references_locked(bool (*contains)(int32_t id));
void bell_profiles_publish_selection_locked(int32_t scheduled_id, bool storage_ready, bool has_periods);
#endif

// The provider is called with the timetable lock already held.
typedef esp_err_t (*bell_profile_schedule_count_t)(int32_t profile_id, size_t *count);
void bell_profiles_register_schedule_counts_locked(bell_profile_schedule_count_t provider);

typedef enum {
    BELL_PROFILES_UNCHANGED,
    BELL_PROFILES_ACTIVE_CHANGED,
    BELL_PROFILES_SELECTION_CHANGED,
    BELL_PROFILES_STORAGE_UNCERTAIN,
} bell_profiles_change_t;

// Register once during startup before profile mutations can run. Calls to both
// hooks happen outside the timetable lock, allowing the scheduler to gate dispatch.
esp_err_t bell_profiles_observe_edits(esp_err_t (*begin)(void), void (*end)(bell_profiles_change_t change));
