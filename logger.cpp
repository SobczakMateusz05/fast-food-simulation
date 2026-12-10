#include "logger.h"
#include "ipc.h"

#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <time.h>
#include <unistd.h>

namespace {
    long long monotonic_ms() {
        timespec now{};
        if (clock_gettime(CLOCK_MONOTONIC, &now) == -1) {
            std::perror("clock_gettime");
            return -1;
        }
        return now.tv_sec * 1000LL + now.tv_nsec / 1000000;
    }

    bool write_event(const Logger& logger, const char* role, const char* event) {
        const long long now = monotonic_ms();
        if (now == -1) {
            return false;
        }

        char line[512];
        const int length = std::snprintf(
            line, sizeof(line), "%lld ms | %s | PID %ld | %s\n",
            now - logger.start_ms, role, static_cast<long>(getpid()), event
        );
        if (length < 0 || static_cast<std::size_t>(length) >= sizeof(line)) {
            std::fprintf(stderr, "Nie udało się przygotować pełnego wpisu do logu.\n");
            return false;
        }

        int written = 0;
        while (written < length) {
            const ssize_t count = write(logger.fd, line + written, length - written);
            if (count == -1 && errno == EINTR) {
                continue;
            }
            if (count <= 0) {
                if (count == 0) {
                    errno = EIO;
                }
                std::perror("write log");
                return false;
            }
            written += static_cast<int>(count);
        }
        return true;
    }
} // namespace

bool init_log(Logger& logger) {
    logger.start_ms = monotonic_ms();
    if (logger.start_ms == -1) {
        return false;
    }

    char filename[] = "fast-food-XXXXXX.log";
    logger.fd = mkstemps(filename, 4);
    if (logger.fd == -1) {
        std::perror("mkstemps");
        return false;
    }

    std::printf("Plik logu: %s\n", filename);
    return true;
}

bool log_event(const Logger& logger, const char* role, const char* event) {
    if (logger.semaphore_id == -1) {
        return write_event(logger, role, event);
    }
    if (!lock_log(logger.semaphore_id)) {
        return false;
    }

    const bool written = write_event(logger, role, event);
    const bool unlocked = unlock_log(logger.semaphore_id);
    return written && unlocked;
}

bool close_log(const Logger& logger) {
    if (close(logger.fd) == -1) {
        std::perror("close log");
        return false;
    }
    return true;
}
