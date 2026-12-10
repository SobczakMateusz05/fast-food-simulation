#include "ipc.h"

#include <cerrno>
#include <cstdio>
#include <new>
#include <sys/sem.h>
#include <sys/shm.h>

namespace {
    constexpr unsigned short state_semaphore = 0;
    constexpr unsigned short log_semaphore = 1;

    union semun {
        int val;
        semid_ds* buf;
        unsigned short* array;
        seminfo* __buf;
    };

    SharedState* attach_state(int shared_id) {
        void* address = shmat(shared_id, nullptr, 0);
        if (address == reinterpret_cast<void*>(-1)) {
            std::perror("shmat");
            return nullptr;
        }
        return static_cast<SharedState*>(address);
    }

    bool detach_state(SharedState* state) {
        if (shmdt(state) == -1) {
            std::perror("shmdt");
            return false;
        }
        return true;
    }

    bool change_semaphore(int semaphore_id, unsigned short number, short change) {
        // SEM_UNDO zwalnia blokadę, także gdy proces zakończy się przed odblokowaniem.
        sembuf operation{number, change, SEM_UNDO};
        while (semop(semaphore_id, &operation, 1) == -1) {
            if (errno != EINTR) {
                std::perror("semop");
                return false;
            }
        }
        return true;
    }
} // namespace

bool create_ipc(IpcResources& ipc) {
    ipc.shared_id = shmget(IPC_PRIVATE, sizeof(SharedState), IPC_CREAT | 0600);
    if (ipc.shared_id == -1) {
        std::perror("shmget");
        return false;
    }

    ipc.state = attach_state(ipc.shared_id);
    if (ipc.state == nullptr) {
        return false;
    }
    new (ipc.state) SharedState{0};

    ipc.semaphore_id = semget(IPC_PRIVATE, 2, IPC_CREAT | 0600);
    if (ipc.semaphore_id == -1) {
        std::perror("semget");
        return false;
    }

    unsigned short initial_values[]{1, 1};
    semun settings{};
    settings.array = initial_values;
    if (semctl(ipc.semaphore_id, 0, SETALL, settings) == -1) {
        std::perror("semctl SETALL");
        return false;
    }
    return true;
}

bool remove_ipc(const IpcResources& ipc) {
    bool success = true;
    if (ipc.semaphore_id != -1 && semctl(ipc.semaphore_id, 0, IPC_RMID) == -1) {
        std::perror("semctl IPC_RMID");
        success = false;
    }
    if (ipc.state != nullptr && !detach_state(ipc.state)) {
        success = false;
    }
    if (ipc.shared_id != -1 && shmctl(ipc.shared_id, IPC_RMID, nullptr) == -1) {
        std::perror("shmctl IPC_RMID");
        success = false;
    }
    return success;
}

bool count_completed_role(int shared_id, int semaphore_id) {
    SharedState* state = attach_state(shared_id);
    if (state == nullptr) {
        return false;
    }

    bool success = change_semaphore(semaphore_id, state_semaphore, -1);
    if (success) {
        ++state->completed_roles;
        success = change_semaphore(semaphore_id, state_semaphore, 1);
    }
    return detach_state(state) && success;
}

bool lock_log(int semaphore_id) {
    return change_semaphore(semaphore_id, log_semaphore, -1);
}

bool unlock_log(int semaphore_id) {
    return change_semaphore(semaphore_id, log_semaphore, 1);
}
