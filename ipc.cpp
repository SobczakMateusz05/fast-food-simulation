#include "ipc.h"
#include "timing.h"

#include <algorithm>
#include <cerrno>
#include <cstdio>
#include <new>
#include <sys/msg.h>
#include <sys/sem.h>
#include <sys/shm.h>

namespace {
    constexpr unsigned short state_semaphore = 0;
    constexpr unsigned short log_semaphore = 1;
    constexpr unsigned short first_entry_gate = 2;
    constexpr unsigned short order_slots = first_entry_gate + max_group_size;

    union semun {
        int val;
        semid_ds* buf;
        unsigned short* array;
        seminfo* __buf;
    };

    unsigned short entry_gate(int group_size) {
        return first_entry_gate + group_size - 1;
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

bool create_ipc(IpcResources& ipc, const Config& config) {
    ipc.shared_id = shmget(IPC_PRIVATE, sizeof(SharedState), IPC_CREAT | 0600);
    if (ipc.shared_id == -1) {
        std::perror("shmget");
        return false;
    }

    ipc.state = attach_state(ipc.shared_id);
    if (ipc.state == nullptr) {
        return false;
    }
    new (ipc.state) SharedState{0, 0, config.capacity, config.containers, {}, config.seed};

    ipc.queue_id = msgget(IPC_PRIVATE, IPC_CREAT | 0600);
    if (ipc.queue_id == -1) {
        std::perror("msgget");
        return false;
    }

    msqid_ds queue_info{};
    if (msgctl(ipc.queue_id, IPC_STAT, &queue_info) == -1) {
        std::perror("msgctl IPC_STAT");
        return false;
    }
    // Każde rozpoczęte zamówienie zajmuje najwyżej jeden komunikat naraz.
    const auto slots = queue_info.msg_qbytes / sizeof(OrderData);
    if (slots < cash_register_count) {
        std::fprintf(stderr, "Kolejka komunikatów jest za mała do obsługi kas.\n");
        return false;
    }

    ipc.semaphore_id = semget(IPC_PRIVATE, order_slots + 1, IPC_CREAT | 0600);
    if (ipc.semaphore_id == -1) {
        std::perror("semget");
        return false;
    }

    unsigned short initial_values[order_slots + 1]{1, 1};
    for (int group = 1; group <= max_group_size; ++group) {
        initial_values[entry_gate(group)] = group > config.capacity;
    }
    initial_values[order_slots] = static_cast<unsigned short>(std::min<unsigned long>(slots, 64));
    semun settings{};
    settings.array = initial_values;
    if (semctl(ipc.semaphore_id, 0, SETALL, settings) == -1) {
        std::perror("semctl SETALL");
        return false;
    }
    return true;
}

bool lock_state(int semaphore_id) {
    return change_semaphore(semaphore_id, state_semaphore, -1);
}

bool unlock_state(int semaphore_id) {
    return change_semaphore(semaphore_id, state_semaphore, 1);
}

bool update_entry_gates(int semaphore_id, int old_free, int new_free) {
    // Bramka grupy ma wartość 0, gdy w lokalu są dla niej miejsca.
    for (int group = 1; group <= max_group_size; ++group) {
        if ((group <= old_free) == (group <= new_free)) {
            continue;
        }
        semun settings{};
        settings.val = group > new_free;
        if (semctl(semaphore_id, entry_gate(group), SETVAL, settings) == -1) {
            std::perror("semctl SETVAL bramka");
            return false;
        }
    }
    return true;
}

EntryWait wait_for_entry(int semaphore_id, int group_size, long long closing_ms) {
    sembuf operation{entry_gate(group_size), 0, 0};
    while (true) {
        const long long now = monotonic_ms();
        if (now == -1) {
            return EntryWait::error;
        }
        if (now >= closing_ms) {
            return EntryWait::closed;
        }
        const timespec remaining = milliseconds(closing_ms - now);
        if (semtimedop(semaphore_id, &operation, 1, &remaining) == 0) {
            return EntryWait::ready;
        }
        if (errno == EAGAIN) {
            return EntryWait::closed;
        }
        if (errno != EINTR) {
            std::perror("semtimedop bramka");
            return EntryWait::error;
        }
    }
}

bool remove_ipc(const IpcResources& ipc) {
    bool success = true;
    if (ipc.queue_id != -1 && msgctl(ipc.queue_id, IPC_RMID, nullptr) == -1) {
        std::perror("msgctl IPC_RMID");
        success = false;
    }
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

    bool success = lock_state(semaphore_id);
    if (success) {
        ++state->completed_roles;
        success = unlock_state(semaphore_id);
    }
    return detach_state(state) && success;
}

bool lock_log(int semaphore_id) {
    return change_semaphore(semaphore_id, log_semaphore, -1);
}

bool unlock_log(int semaphore_id) {
    return change_semaphore(semaphore_id, log_semaphore, 1);
}

bool reserve_order_slot(int semaphore_id) {
    return change_semaphore(semaphore_id, order_slots, -1);
}

bool release_order_slot(int semaphore_id) {
    return change_semaphore(semaphore_id, order_slots, 1);
}
