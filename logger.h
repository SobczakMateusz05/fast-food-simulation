#pragma once

struct Logger {
    int fd = -1;
    long long start_ms = 0;
    int semaphore_id = -1;
};

bool init_log(Logger& logger);
bool log_event(const Logger& logger, const char* role, const char* event);
bool close_log(const Logger& logger);
