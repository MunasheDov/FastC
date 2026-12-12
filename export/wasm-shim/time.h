#pragma once
#include <stddef.h>
#include <stdint.h>
struct timespec { int64_t tv_sec; int64_t tv_nsec; };
#define CLOCK_MONOTONIC 1
int clock_gettime(int clk, struct timespec *ts);
