#include "ipc.h"
#include "timing.h"

#include <algorithm>
#include <cerrno>
#include <csignal>
#include <cstdio>
#include <new>
#include <sys/msg.h>
#include <sys/sem.h>
#include <sys/shm.h>

namespace {
    constexpr unsigned short state_semaphore = 0;
    constexpr unsigned short log_semaphore = 1;
    constexpr unsigned short first_entry_gate = 2;
    constexpr unsigned short order_slots = first_entry_gate + 2 * max_group_size;
    constexpr unsigned short first_cash_signal = order_slots + 1;
    constexpr unsigned short first_restroom = first_cash_signal + cash_register_count;
    constexpr int semaphore_count = first_restroom + restroom_limits.size();

    union semun {
        int val;
        semid_ds* buf;
        unsigned short* array;
        seminfo* __buf;
    };

    unsigned short entry_gate(int group_size, bool priority) {
        return first_entry_gate + group_size - 1 + (priority ? max_group_size : 0);
    }

    bool change_semaphore(int semaphore_id, unsigned short number, short change, short flags = SEM_UNDO) {
        // SEM_UNDO zwalnia blokadę, także gdy proces zakończy się przed odblokowaniem.
        sembuf operation{number, change, flags};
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

    ipc.semaphore_id = semget(IPC_PRIVATE, semaphore_count, IPC_CREAT | 0600);
    if (ipc.semaphore_id == -1) {
        std::perror("semget");
        return false;
    }

    unsigned short initial_values[semaphore_count]{1, 1};
    for (int group = 1; group <= max_group_size; ++group) {
        initial_values[entry_gate(group, false)] = group > config.capacity;
        initial_values[entry_gate(group, true)] = group > config.capacity;
    }
    initial_values[order_slots] = static_cast<unsigned short>(std::min<unsigned long>(slots, 64));
    for (std::size_t i = 0; i < restroom_limits.size(); ++i) {
        initial_values[first_restroom + i] = restroom_limits[i];
    }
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

bool priority_group_fits(const SharedState& state) {
    const int free_places = state.capacity - state.people_inside;
    for (int group = 1; group <= std::min(max_group_size, free_places); ++group) {
        if (state.priority_at_entry[group - 1] > 0) {
            return true;
        }
    }
    return false;
}

bool update_entry_gates(int semaphore_id, const SharedState& state) {
    const int free_places = state.capacity - state.people_inside;
    const bool priority_fits = priority_group_fits(state);
    for (bool priority : {false, true}) {
        for (int group = 1; group <= max_group_size; ++group) {
            semun settings{};
            settings.val = group > free_places || (!priority && priority_fits);
            if (semctl(semaphore_id, entry_gate(group, priority), SETVAL, settings) == -1) {
                std::perror("semctl SETVAL bramka");
                return false;
            }
        }
    }
    return true;
}

EntryWait wait_for_entry(int semaphore_id, int group_size, bool priority, long long closing_ms) {
    sembuf operation{entry_gate(group_size, priority), 0, 0};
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

int lock_cash_control(int semaphore_id) {
    sembuf operations[]{{state_semaphore, -1, SEM_UNDO}, {log_semaphore, -1, SEM_UNDO}};
    const timespec timeout = milliseconds(50);
    for (;;) {
        sigset_t pending;
        if (sigpending(&pending) == -1) {
            std::perror("sigpending");
            return -1;
        }
        if (sigismember(&pending, SIGINT) == 1) {
            return SIGINT;
        }
        if (sigismember(&pending, SIGTERM) == 1) {
            return SIGTERM;
        }
        // Kierownik sprawdza przerwanie także wtedy, gdy potomek trzyma blokadę.
        if (semtimedop(semaphore_id, operations, 2, &timeout) == 0) {
            return 0;
        }
        if (errno != EAGAIN && errno != EINTR) {
            std::perror("semtimedop sterowanie kasami");
            return -1;
        }
    }
}

bool reserve_order_slot(int semaphore_id) {
    return change_semaphore(semaphore_id, order_slots, -1);
}

bool release_order_slot(int semaphore_id) {
    return change_semaphore(semaphore_id, order_slots, 1);
}

bool notify_cash_register(int semaphore_id, int register_number) {
    return change_semaphore(semaphore_id, first_cash_signal + register_number - 1, 1, 0);
}

bool wait_for_order(int semaphore_id, int register_number) {
    return change_semaphore(semaphore_id, first_cash_signal + register_number - 1, -1, 0);
}

bool enter_restroom(int semaphore_id, Restroom restroom) {
    return change_semaphore(semaphore_id, first_restroom + static_cast<int>(restroom), -1);
}

bool leave_restroom(int semaphore_id, Restroom restroom) {
    return change_semaphore(semaphore_id, first_restroom + static_cast<int>(restroom), 1);
}
