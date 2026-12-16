#include "bell_date.h"

#include <stdio.h>
#include <string.h>

bool bell_date_key_valid(uint32_t key)
{
    unsigned year = key / 10000U;
    unsigned month = key / 100U % 100U;
    unsigned day = key % 100U;
    if (year < 2000 || year > 2099 || month < 1 || month > 12 || day < 1) {
        return false;
    }
    static const uint8_t days_per_month[] = {31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};
    return day <= (unsigned)days_per_month[month - 1] + (month == 2 && year % 4U == 0);
}

bool bell_date_parse(const char *text, uint32_t *key)
{
    if (text == NULL || key == NULL || strlen(text) != BELL_DATE_TEXT_CAPACITY - 1) {
        return false;
    }
    uint32_t value = 0;
    for (size_t i = 0; i < BELL_DATE_TEXT_CAPACITY - 1; ++i) {
        if (i == 4 || i == 7) {
            if (text[i] != '-') {
                return false;
            }
        } else {
            if (text[i] < '0' || text[i] > '9') {
                return false;
            }
            value = value * 10U + (unsigned)(text[i] - '0');
        }
    }
    if (!bell_date_key_valid(value)) {
        return false;
    }
    *key = value;
    return true;
}

void bell_date_format(uint32_t key, char text[BELL_DATE_TEXT_CAPACITY])
{
    snprintf(text, BELL_DATE_TEXT_CAPACITY, "%04u-%02u-%02u", (unsigned)(key / 10000U % 10000U),
             (unsigned)(key / 100U % 100U), (unsigned)(key % 100U));
}
