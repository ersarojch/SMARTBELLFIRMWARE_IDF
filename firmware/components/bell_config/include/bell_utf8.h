#pragma once

#include <stddef.h>

/* The caller has at least one byte and starts at a non-ASCII character. */
static inline size_t bell_utf8_sequence_length(const char *text, size_t remaining)
{
    unsigned char first = text[0];
    size_t count;
    if (first >= 0xc2 && first <= 0xdf) {
        count = 2;
    } else if (first >= 0xe0 && first <= 0xef) {
        count = 3;
    } else if (first >= 0xf0 && first <= 0xf4) {
        count = 4;
    } else {
        return 0;
    }
    if (remaining < count) {
        return 0;
    }
    unsigned char second = text[1];
    if ((first == 0xe0 && second < 0xa0) || (first == 0xed && second >= 0xa0) ||
        (first == 0xf0 && second < 0x90) || (first == 0xf4 && second >= 0x90)) {
        return 0;
    }
    for (size_t i = 1; i < count; ++i) {
        if (((unsigned char)text[i] & 0xc0) != 0x80) {
            return 0;
        }
    }
    return count;
}
