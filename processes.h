#pragma once

#include <string>

struct Config;

int run_restaurant(const Config& config);
int run_role(
    const std::string& role, const char* shared_id, const char* semaphore_id,
    const char* log_fd, const char* log_start, const char* closing, const char* group_size
);
