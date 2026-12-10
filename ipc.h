#pragma once

struct SharedState {
    int completed_roles;
};

struct IpcResources {
    int shared_id = -1;
    int semaphore_id = -1;
    SharedState* state = nullptr;
};

bool create_ipc(IpcResources& ipc);
bool remove_ipc(const IpcResources& ipc);
bool count_completed_role(int shared_id, int semaphore_id);
bool lock_log(int semaphore_id);
bool unlock_log(int semaphore_id);
