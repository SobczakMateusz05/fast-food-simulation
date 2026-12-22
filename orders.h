#pragma once

#include "config.h"

#include <sys/types.h>

struct Logger;
struct SharedState;

constexpr int cash_register_count = 4;
constexpr int active_cash_registers = 2;

enum class OrderStage { order, price, unavailable, replacement, cancelled, payment, receipt, closing };

struct OrderData {
    OrderStage stage;
    pid_t client;
    std::array<int, container_count> basket;
    int amount;
};

bool place_order(SharedState& state, const Logger& logger, int queue_id, int visit_number, bool priority);
bool run_cash_register(int shared_id, const Logger& logger, int queue_id, int register_number);
bool close_cash_registers(int queue_id, int semaphore_id);
