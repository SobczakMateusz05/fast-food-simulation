#include "visits.h"
#include "ipc.h"
#include "logger.h"
#include "orders.h"
#include "timing.h"

#include <cstdio>

namespace {
    constexpr long long visit_duration_ms = 100;

    enum class Admission { entered, waiting, closed, error };

    bool change_occupancy(SharedState& state, const Logger& logger, int difference) {
        const int old_free = state.capacity - state.people_inside;
        state.people_inside += difference;
        if (!update_entry_gates(logger.semaphore_id, old_free, state.capacity - state.people_inside)) {
            return false;
        }

        char event[96];
        std::snprintf(event, sizeof(event), "%s: grupa=%d, w lokalu=%d/%d",
                      difference > 0 ? "Wejście" : "Wyjście",
                      difference > 0 ? difference : -difference, state.people_inside, state.capacity);
        return log_event(logger, "klient", event);
    }

    Admission try_enter(SharedState& state, const Logger& logger, int group, long long closing_ms) {
        if (!lock_state(logger.semaphore_id)) {
            return Admission::error;
        }

        Admission result = Admission::waiting;
        const long long now = monotonic_ms();
        if (now == -1) {
            result = Admission::error;
        } else if (now >= closing_ms) {
            result = Admission::closed;
        } else if (group <= state.capacity - state.people_inside) {
            result = change_occupancy(state, logger, group) ? Admission::entered : Admission::error;
        }
        return unlock_state(logger.semaphore_id) ? result : Admission::error;
    }

    bool run_visit(
        SharedState& state, const Logger& logger, int group, long long closing_ms, int queue_id, int visit_number
    ) {
        Admission admission = try_enter(state, logger, group, closing_ms);
        if (admission == Admission::waiting) {
            char event[64];
            std::snprintf(event, sizeof(event), "Oczekiwanie na wejście: grupa=%d", group);
            if (!log_event(logger, "klient", event)) {
                return false;
            }
        }

        while (admission == Admission::waiting) {
            const auto ready = wait_for_entry(logger.semaphore_id, group, closing_ms);
            if (ready == EntryWait::error) {
                return false;
            }
            if (ready == EntryWait::closed) {
                admission = Admission::closed;
                break;
            }
            admission = try_enter(state, logger, group, closing_ms);
        }

        if (admission == Admission::closed) {
            return log_event(logger, "klient", "Rezygnacja z wejścia po zamknięciu");
        }
        if (admission == Admission::error) {
            return false;
        }

        const long long now = monotonic_ms();
        const bool finished = now != -1 && place_order(state, logger, queue_id, visit_number)
            && sleep_until(now + visit_duration_ms);
        if (!lock_state(logger.semaphore_id)) {
            return false;
        }
        const bool left = change_occupancy(state, logger, -group);
        const bool unlocked = unlock_state(logger.semaphore_id);
        return finished && left && unlocked;
    }
} // namespace

bool visit_restaurant(
    int shared_id, const Logger& logger, int group, long long closing_ms, int queue_id, int visit_number
) {
    SharedState* state = attach_state(shared_id);
    if (state == nullptr) {
        return false;
    }

    const bool success = run_visit(*state, logger, group, closing_ms, queue_id, visit_number);
    return detach_state(state) && success;
}
