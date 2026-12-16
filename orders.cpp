#include "orders.h"
#include "ipc.h"
#include "kitchen.h"
#include "logger.h"
#include "timing.h"

#include <cerrno>
#include <cstdio>
#include <random>
#include <sys/msg.h>
#include <unistd.h>

namespace {
    constexpr int max_order_items = 3;
    constexpr long long payment_time_ms = 20;

    struct Message {
        long type;
        OrderData data;
    };

    long receipt_type(pid_t client) {
        return 2L * cash_register_count + client;
    }

    bool send_message(int queue_id, long type, const OrderData& data, int flags = 0) {
        const Message message{type, data};
        while (msgsnd(queue_id, &message, sizeof(message.data), flags) == -1) {
            if (errno != EINTR) {
                std::perror("msgsnd");
                return false;
            }
        }
        return true;
    }

    bool receive_message(int queue_id, long type, OrderData& data) {
        Message message{};
        ssize_t size;
        do {
            size = msgrcv(queue_id, &message, sizeof(message.data), type, 0);
        } while (size == -1 && errno == EINTR);
        if (size == -1) {
            std::perror("msgrcv");
            return false;
        }
        if (size != static_cast<ssize_t>(sizeof(message.data))) {
            std::fprintf(stderr, "Nieprawidłowy rozmiar komunikatu zamówienia.\n");
            return false;
        }
        data = message.data;
        return true;
    }

    int choose_register(SharedState& state, const Logger& logger) {
        if (!lock_state(logger.semaphore_id)) {
            return 0;
        }
        int shortest = state.next_register;
        for (int i = 0; i < active_cash_registers; ++i) {
            if (state.waiting[i] < state.waiting[shortest]) {
                shortest = i;
            }
        }
        state.next_register = (shortest + 1) % active_cash_registers;
        ++state.waiting[shortest];
        char event[96];
        std::snprintf(event, sizeof(event), "Kolejka: kasa=%d, oczekujący=%d",
                      shortest + 1, state.waiting[shortest]);
        const bool logged = log_event(logger, "klient", event);
        const bool unlocked = unlock_state(logger.semaphore_id);
        return logged && unlocked ? shortest + 1 : 0;
    }

    int basket_price(const OrderData& order) {
        int items = 0;
        int price = 0;
        for (int i = 0; i < container_count; ++i) {
            const int quantity = order.basket[i];
            if (quantity < 0 || quantity > max_order_items) {
                return 0;
            }
            items += quantity;
            price += quantity * menu[i].price_grosze;
        }
        return items <= max_order_items ? price : 0;
    }

    bool reserve_basket(SharedState& state, const Logger& logger, int register_number, OrderData& order) {
        if (!lock_state(logger.semaphore_id)) {
            return false;
        }
        --state.waiting[register_number - 1];
        char event[128];
        std::snprintf(event, sizeof(event), "Obsługa zamówienia: kasa=%d, klient=%ld, oczekujący=%d",
                      register_number, static_cast<long>(order.client), state.waiting[register_number - 1]);
        if (!log_event(logger, "kasa", event)) {
            unlock_state(logger.semaphore_id);
            return false;
        }
        for (int i = 0; i < container_count; ++i) {
            if (state.stock[i] < order.basket[i]) {
                order.stage = OrderStage::unavailable;
                order.amount = 0;
                return unlock_state(logger.semaphore_id);
            }
        }
        for (int i = 0; i < container_count; ++i) {
            state.stock[i] -= order.basket[i];
        }
        bool logged = true;
        for (int i = 0; i < container_count; ++i) {
            if (order.basket[i] > 0) {
                std::snprintf(event, sizeof(event), "Rezerwacja: klient=%ld, %s x%d, P%d=%d/%d",
                              static_cast<long>(order.client), menu[i].code, order.basket[i],
                              i + 1, state.stock[i], state.container_limits[i]);
                logged = log_event(logger, "kasa", event) && logged;
            }
        }
        order.stage = OrderStage::price;
        return unlock_state(logger.semaphore_id) && logged;
    }

    bool serve_order(SharedState& state, const Logger& logger, int queue_id, int register_number, OrderData order) {
        order.amount = basket_price(order);
        if (order.stage != OrderStage::order || order.client <= 0 || order.amount == 0) {
            std::fprintf(stderr, "Nieprawidłowy komunikat zamówienia.\n");
            return false;
        }
        if (!reserve_basket(state, logger, register_number, order)) {
            return false;
        }

        const long reply_type = receipt_type(order.client);
        if (order.stage == OrderStage::unavailable) {
            return send_message(queue_id, reply_type, order);
        }

        char event[128];
        std::snprintf(event, sizeof(event), "Przyjęcie zamówienia: kasa=%d, klient=%ld, kwota=%d gr",
                      register_number, static_cast<long>(order.client), order.amount);
        if (!log_event(logger, "kasa", event) || !send_message(queue_id, reply_type, order)) {
            return false;
        }
        OrderData payment{};
        if (!receive_message(queue_id, cash_register_count + register_number, payment)) {
            return false;
        }
        if (payment.stage != OrderStage::payment || payment.client != order.client || payment.amount != order.amount) {
            std::fprintf(stderr, "Nieprawidłowy komunikat płatności.\n");
            return false;
        }
        const long long now = monotonic_ms();
        if (now == -1 || !sleep_until(now + payment_time_ms)) {
            return false;
        }
        std::snprintf(event, sizeof(event), "Płatność przyjęta: kasa=%d, klient=%ld, kwota=%d gr",
                      register_number, static_cast<long>(order.client), order.amount);
        order.stage = OrderStage::receipt;
        return log_event(logger, "kasa", event) && send_message(queue_id, reply_type, order);
    }

    bool order_and_pay(SharedState& state, const Logger& logger, int queue_id, int visit_number) {
        const int register_number = choose_register(state, logger);
        if (register_number == 0) {
            return false;
        }

        OrderData order{OrderStage::order, getpid(), {}, 0};
        std::seed_seq seed{state.seed, static_cast<unsigned int>(visit_number)};
        std::mt19937 random(seed);
        std::uniform_int_distribution<int> items(1, max_order_items);
        std::uniform_int_distribution<int> product(0, container_count - 1);
        const int count = items(random);
        for (int i = 0; i < count; ++i) {
            ++order.basket[product(random)];
        }

        if (!send_message(queue_id, register_number, order)) {
            return false;
        }
        const long reply_type = receipt_type(order.client);
        OrderData reply{};
        if (!receive_message(queue_id, reply_type, reply)) {
            return false;
        }
        if (reply.stage == OrderStage::unavailable) {
            return log_event(logger, "klient", "Brak produktu: zamówienie anulowane");
        }
        if (reply.stage != OrderStage::price || reply.client != order.client || reply.amount != basket_price(order)) {
            std::fprintf(stderr, "Nieprawidłowa wycena zamówienia.\n");
            return false;
        }

        reply.stage = OrderStage::payment;
        const int amount = reply.amount;
        if (!send_message(queue_id, cash_register_count + register_number, reply)
            || !receive_message(queue_id, reply_type, reply)) {
            return false;
        }
        if (reply.stage != OrderStage::receipt || reply.client != order.client || reply.amount != amount) {
            std::fprintf(stderr, "Nieprawidłowe potwierdzenie płatności.\n");
            return false;
        }
        char event[96];
        std::snprintf(event, sizeof(event), "Potwierdzenie płatności: kasa=%d, kwota=%d gr", register_number, amount);
        return log_event(logger, "klient", event);
    }

    bool serve_queue(SharedState& state, const Logger& logger, int queue_id, int register_number) {
        while (true) {
            OrderData order{};
            if (!receive_message(queue_id, register_number, order)) {
                return false;
            }
            if (order.stage == OrderStage::closing) {
                return true;
            }
            if (!serve_order(state, logger, queue_id, register_number, order)) {
                return false;
            }
        }
    }
} // namespace

bool place_order(SharedState& state, const Logger& logger, int queue_id, int visit_number) {
    if (!reserve_order_slot(logger.semaphore_id)) {
        return false;
    }
    const bool success = order_and_pay(state, logger, queue_id, visit_number);
    return release_order_slot(logger.semaphore_id) && success;
}

bool run_cash_register(int shared_id, const Logger& logger, int queue_id, int register_number) {
    SharedState* state = attach_state(shared_id);
    if (state == nullptr) {
        return false;
    }
    const bool success = serve_queue(*state, logger, queue_id, register_number);
    return detach_state(state) && success;
}

bool close_cash_registers(int queue_id) {
    const OrderData message{OrderStage::closing, 0, {}, 0};
    for (int number = 1; number <= cash_register_count; ++number) {
        if (!send_message(queue_id, number, message, IPC_NOWAIT)) {
            return false;
        }
    }
    return true;
}
