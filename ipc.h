#pragma once

struct SharedState {
    long long completed_roles;
    int people_inside;
    int capacity;
};

constexpr int max_group_size = 4;

enum class EntryWait { ready, closed, error };

struct IpcResources {
    int shared_id = -1;
    int semaphore_id = -1;
    SharedState* state = nullptr;
};

bool create_ipc(IpcResources& ipc, int capacity);
bool remove_ipc(const IpcResources& ipc);
SharedState* attach_state(int shared_id);
bool detach_state(SharedState* state);
bool lock_state(int semaphore_id);
bool unlock_state(int semaphore_id);
bool update_entry_gates(int semaphore_id, int old_free, int new_free);
EntryWait wait_for_entry(int semaphore_id, int group_size, long long closing_ms);
bool count_completed_role(int shared_id, int semaphore_id);
bool lock_log(int semaphore_id);
bool unlock_log(int semaphore_id);
