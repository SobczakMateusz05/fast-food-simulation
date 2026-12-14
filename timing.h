#pragma once

#include <time.h>

timespec milliseconds(long long value);
long long monotonic_ms();
bool sleep_until(long long deadline);
