#pragma once

#include <string>

struct Config;

int run_restaurant(const Config& config);
int run_role(
    const std::string& role, const char* shared_id, const char* semaphore_id,
    const char* log_fd, const char* log_start, const char* closing, const char* role_number,
    const char* queue_id, const char* visit_number
);
