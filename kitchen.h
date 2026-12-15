#pragma once

#include "config.h"

struct Logger;

struct Product {
    const char* code;
    int price_grosze;
};

extern const std::array<Product, container_count> menu;

bool run_kitchen(int shared_id, const Logger& logger, long long closing_ms);
