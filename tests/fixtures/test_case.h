#pragma once

#include <stdio.h>

#define RUN_CASE(test) do {             \
    puts("CASE START " #test);         \
    fflush(stdout);                    \
    test();                            \
    puts("CASE PASS " #test);          \
    fflush(stdout);                    \
} while (0)
