#include "restrooms.h"
#include "ipc.h"
#include "logger.h"
#include "timing.h"

#include <cstdio>

namespace {
    constexpr long long restroom_time_ms = 50;
    constexpr const char* restroom_names[]{"damska", "męska", "dostępna"};

    bool record_visit(SharedState& state, const Logger& logger, Restroom restroom, bool entering, bool paid_fee) {
        if (!lock_state(logger.semaphore_id)) {
            return false;
        }
        const int index = static_cast<int>(restroom);
        state.restroom_occupancy[index] += entering ? 1 : -1;
        char event[128];
        std::snprintf(event, sizeof(event), "Łazienka: %s, typ=%s, zajętość=%d/%d, dostęp=%s",
                      entering ? "wejście" : "wyjście", restroom_names[index],
                      state.restroom_occupancy[index], restroom_limits[index], paid_fee ? "opłata" : "zakup");
        const bool logged = log_event(logger, "klient", event);
        return unlock_state(logger.semaphore_id) && logged;
    }
} // namespace

bool use_restroom(SharedState& state, const Logger& logger, Restroom restroom, bool paid_fee) {
    if (!enter_restroom(logger.semaphore_id, restroom)) {
        return false;
    }

    if (!record_visit(state, logger, restroom, true, paid_fee)) {
        leave_restroom(logger.semaphore_id, restroom);
        return false;
    }
    const long long now = monotonic_ms();
    const bool finished = now != -1 && sleep_until(now + restroom_time_ms);
    const bool left = record_visit(state, logger, restroom, false, paid_fee);
    const bool released = leave_restroom(logger.semaphore_id, restroom);
    return finished && left && released;
}
