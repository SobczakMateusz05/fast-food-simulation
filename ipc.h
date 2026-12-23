#pragma once

#include "config.h"
#include "orders.h"
#include "restrooms.h"

constexpr int max_group_size = 4;

struct SharedState {
    long long completed_roles;
    int people_inside;
    int capacity;
    std::array<int, container_count> container_limits;
    std::array<int, container_count> stock;
    std::uint32_t seed;
    std::array<int, cash_register_count> waiting{};
    std::array<CashState, cash_register_count> cash_state{
        CashState::open, CashState::open, CashState::closed, CashState::closed
    };
    std::array<bool, cash_register_count> cash_busy{};
    int next_register = 0;
    std::array<int, max_group_size> priority_at_entry{};
    std::array<int, restroom_limits.size()> restroom_occupancy{};
};

enum class EntryWait { ready, closed, error };

struct IpcResources {
    int shared_id = -1;
    int semaphore_id = -1;
    int queue_id = -1;
    SharedState* state = nullptr;
};

bool create_ipc(IpcResources& ipc, const Config& config);
bool remove_ipc(const IpcResources& ipc);
SharedState* attach_state(int shared_id);
bool detach_state(SharedState* state);
bool lock_state(int semaphore_id);
bool unlock_state(int semaphore_id);
bool priority_group_fits(const SharedState& state);
bool update_entry_gates(int semaphore_id, const SharedState& state);
EntryWait wait_for_entry(int semaphore_id, int group_size, bool priority, long long closing_ms);
bool count_completed_role(int shared_id, int semaphore_id);
bool lock_log(int semaphore_id);
bool unlock_log(int semaphore_id);
int lock_cash_control(int semaphore_id);
bool reserve_order_slot(int semaphore_id);
bool release_order_slot(int semaphore_id);
bool notify_cash_register(int semaphore_id, int register_number);
bool wait_for_order(int semaphore_id, int register_number);
bool enter_restroom(int semaphore_id, Restroom restroom);
bool leave_restroom(int semaphore_id, Restroom restroom);
