#include "timing.h"

#include <cerrno>
#include <cstdio>

timespec milliseconds(long long value) {
    return {static_cast<time_t>(value / 1000), static_cast<long>(value % 1000 * 1000000)};
}

long long monotonic_ms() {
    timespec now{};
    if (clock_gettime(CLOCK_MONOTONIC, &now) == -1) {
        std::perror("clock_gettime");
        return -1;
    }
    return now.tv_sec * 1000LL + now.tv_nsec / 1000000;
}

bool sleep_until(long long deadline) {
    const timespec until = milliseconds(deadline);
    int error;
    do {
        error = clock_nanosleep(CLOCK_MONOTONIC, TIMER_ABSTIME, &until, nullptr);
    } while (error == EINTR);
    if (error != 0) {
        errno = error;
        std::perror("clock_nanosleep");
        return false;
    }
    return true;
}
