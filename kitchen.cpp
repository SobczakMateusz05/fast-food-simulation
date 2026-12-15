#include "kitchen.h"
#include "ipc.h"
#include "logger.h"
#include "timing.h"

#include <algorithm>
#include <cstdio>
#include <random>

const std::array<Product, container_count> menu{{
    {"D1", 1290}, {"D2", 1490}, {"D3", 1690},
    {"D4", 1890}, {"D5", 2190}, {"D6", 2490},
    {"N1", 500}, {"N2", 650}, {"N3", 800},
}};

namespace {
    bool add_product(SharedState& state, const Logger& logger, int index, long long closing_ms) {
        if (!lock_state(logger.semaphore_id)) {
            return false;
        }

        const long long now = monotonic_ms();
        bool success = now != -1;
        if (success && now < closing_ms && state.stock[index] < state.container_limits[index]) {
            ++state.stock[index];
            char event[128];
            std::snprintf(event, sizeof(event), "Produkcja: %s, P%d=%d/%d, cena=%d gr",
                          menu[index].code, index + 1, state.stock[index],
                          state.container_limits[index], menu[index].price_grosze);
            success = log_event(logger, "kucharz", event);
        }

        return unlock_state(logger.semaphore_id) && success;
    }

    bool produce_until_closing(SharedState& state, const Logger& logger, long long closing_ms) {
        std::mt19937 random(state.seed);
        std::uniform_int_distribution<int> delay_ms(15, 35);
        std::uniform_int_distribution<int> product(0, container_count - 1);
        while (true) {
            const long long now = monotonic_ms();
            if (now == -1) {
                return false;
            }
            if (now >= closing_ms) {
                return true;
            }

            const long long next = std::min(now + delay_ms(random), closing_ms);
            if (!sleep_until(next)) {
                return false;
            }
            if (next == closing_ms) {
                return true;
            }
            if (!add_product(state, logger, product(random), closing_ms)) {
                return false;
            }
        }
    }
} // namespace

bool run_kitchen(int shared_id, const Logger& logger, long long closing_ms) {
    SharedState* state = attach_state(shared_id);
    if (state == nullptr) {
        return false;
    }

    const bool success = produce_until_closing(*state, logger, closing_ms);
    return detach_state(state) && success;
}
