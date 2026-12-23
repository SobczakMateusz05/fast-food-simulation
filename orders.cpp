#include "orders.h"
#include "ipc.h"
#include "kitchen.h"
#include "logger.h"
#include "timing.h"

#include <algorithm>
#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <random>
#include <sys/msg.h>
#include <unistd.h>

namespace {
    constexpr int max_order_items = 3;
    constexpr int queue_threshold = 7;
    constexpr long long payment_time_ms = 20;

    struct Message {
        long type;
        OrderData data;
    };

    long receipt_type(pid_t client) {
        return 3L * cash_register_count + client;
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

    ssize_t read_message(int queue_id, long type, Message& message, int flags) {
        ssize_t size;
        do {
            size = msgrcv(queue_id, &message, sizeof(message.data), type, flags);
        } while (size == -1 && errno == EINTR);
        return size;
    }

    bool decode_message(const Message& message, ssize_t size, OrderData& data) {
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

    bool receive_message(int queue_id, long type, OrderData& data) {
        Message message{};
        const auto size = read_message(queue_id, type, message, 0);
        return decode_message(message, size, data);
    }

    bool log_cash_change(const SharedState& state, const Logger& logger, int index, const char* event) {
        const auto open = std::count(state.cash_state.begin(), state.cash_state.end(), CashState::open);
        char message[128];
        std::snprintf(message, sizeof(message), "%s: kasa=%d, oczekujący=%d, czynne=%d",
                      event, index + 1, state.waiting[index], static_cast<int>(open));
        return log_event(logger, "kasa", message);
    }

    bool open_next_register(SharedState& state, const Logger& logger, bool manual) {
        for (int i = 0; i < cash_register_count; ++i) {
            if (state.cash_state[i] == CashState::closed) {
                state.cash_state[i] = CashState::open;
                return log_cash_change(state, logger, i, "Otwarcie kasy");
            }
        }
        return !manual || log_event(logger, "kierownik", "Otwarcie pominięte: brak zamkniętej kasy");
    }

    // Zmiany stanu kas i długości kolejek wykonujemy pod tą samą blokadą.
    bool open_if_needed(SharedState& state, const Logger& logger) {
        for (int i = 0; i < cash_register_count; ++i) {
            if (state.cash_state[i] == CashState::open && state.waiting[i] > queue_threshold) {
                return open_next_register(state, logger, false);
            }
        }
        return true;
    }

    bool finish_draining(SharedState& state, const Logger& logger, int index) {
        if (state.cash_state[index] == CashState::draining && !state.cash_busy[index] && state.waiting[index] == 0) {
            state.cash_state[index] = CashState::closed;
            return log_cash_change(state, logger, index, "Zamknięcie kasy");
        }
        return true;
    }

    bool drain_if_needed(SharedState& state, const Logger& logger, bool manual = false) {
        int waiting = 0;
        int open = 0;
        int shortest = -1;
        for (int i = 0; i < cash_register_count; ++i) {
            waiting += state.waiting[i];
            if (state.cash_state[i] == CashState::open) {
                ++open;
                if (shortest == -1 || state.waiting[i] <= state.waiting[shortest]) {
                    shortest = i;
                }
            }
        }
        if (open <= minimum_cash_registers) {
            return !manual || log_event(logger, "kierownik", "Wygaszanie pominięte: wymagane dwie czynne kasy");
        }
        if (!manual && waiting >= queue_threshold * (open - 1)) {
            return true;
        }

        state.cash_state[shortest] = CashState::draining;
        return log_cash_change(state, logger, shortest, "Wygaszanie kasy")
            && finish_draining(state, logger, shortest);
    }

    int enqueue_order(
        SharedState& state, const Logger& logger, int queue_id, const OrderData& order, bool priority
    ) {
        if (!lock_state(logger.semaphore_id)) {
            return 0;
        }
        int shortest = -1;
        for (int offset = 0; offset < cash_register_count; ++offset) {
            const int i = (state.next_register + offset) % cash_register_count;
            if (state.cash_state[i] == CashState::open
                && (shortest == -1 || state.waiting[i] < state.waiting[shortest])) {
                shortest = i;
            }
        }
        if (shortest == -1) {
            unlock_state(logger.semaphore_id);
            return 0;
        }
        state.next_register = (shortest + 1) % cash_register_count;
        ++state.waiting[shortest];
        char event[96];
        std::snprintf(event, sizeof(event), "Kolejka: kasa=%d, oczekujący=%d",
                      shortest + 1, state.waiting[shortest]);
        const int number = shortest + 1;
        const long type = number + (priority ? cash_register_count : 0);
        // Miejsce w kolejce zarezerwowano przed przejęciem blokady stanu.
        const bool sent = log_event(logger, "klient", event) && send_message(queue_id, type, order, IPC_NOWAIT)
            && notify_cash_register(logger.semaphore_id, number) && open_if_needed(state, logger);
        const bool unlocked = unlock_state(logger.semaphore_id);
        return sent && unlocked ? number : 0;
    }

    bool take_order(SharedState& state, const Logger& logger, int queue_id, int number, OrderData& order) {
        if (!wait_for_order(logger.semaphore_id, number) || !lock_state(logger.semaphore_id)) {
            return false;
        }
        Message message{};
        auto size = read_message(queue_id, cash_register_count + number, message, IPC_NOWAIT);
        const bool priority = size >= 0;
        if (size == -1 && errno == ENOMSG) {
            size = read_message(queue_id, number, message, IPC_NOWAIT);
        }
        bool success = decode_message(message, size, order);
        if (success && (order.stage == OrderStage::order || order.stage == OrderStage::restroom_fee)) {
            --state.waiting[number - 1];
            state.cash_busy[number - 1] = true;
            char event[128];
            std::snprintf(event, sizeof(event), "Obsługa zamówienia: kasa=%d, klient=%ld, oczekujący=%d",
                          number, static_cast<long>(order.client), state.waiting[number - 1]);
            success = log_event(logger, "kasa", event);
            if (success && priority) {
                std::snprintf(event, sizeof(event), "Pierwszeństwo przy kasie: kasa=%d, klient=%ld",
                              number, static_cast<long>(order.client));
                success = log_event(logger, "kasa", event);
            }
            if (success) {
                success = drain_if_needed(state, logger);
            }
        }
        return unlock_state(logger.semaphore_id) && success;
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

    bool reserve_basket(SharedState& state, const Logger& logger, OrderData& order) {
        if (!lock_state(logger.semaphore_id)) {
            return false;
        }
        char event[128];
        for (int i = 0; i < container_count; ++i) {
            if (state.stock[i] < order.basket[i]) {
                order.stage = OrderStage::unavailable;
                order.amount = 0;
                // Przy braku koszyk w odpowiedzi zawiera aktualną dostępność produktów.
                order.basket = state.stock;
                std::snprintf(event, sizeof(event), "Brak produktu: klient=%ld, produkt=%s",
                              static_cast<long>(order.client), menu[i].code);
                const bool logged = log_event(logger, "kasa", event);
                return unlock_state(logger.semaphore_id) && logged;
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

    bool collect_payment(
        const Logger& logger, int queue_id, int register_number, OrderData order, bool restroom_fee
    ) {
        const long reply_type = receipt_type(order.client);
        const long client_type = 2L * cash_register_count + register_number;
        char event[128];
        std::snprintf(event, sizeof(event), "%s: kasa=%d, klient=%ld, kwota=%d gr",
                      restroom_fee ? "Wycena opłaty za łazienkę" : "Przyjęcie zamówienia",
                      register_number, static_cast<long>(order.client), order.amount);
        if (!log_event(logger, "kasa", event) || !send_message(queue_id, reply_type, order)) {
            return false;
        }
        OrderData payment{};
        if (!receive_message(queue_id, client_type, payment)) {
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
        std::snprintf(event, sizeof(event), "%s: kasa=%d, klient=%ld, kwota=%d gr",
                      restroom_fee ? "Opłata za łazienkę przyjęta" : "Płatność przyjęta",
                      register_number, static_cast<long>(order.client), order.amount);
        order.stage = OrderStage::receipt;
        return log_event(logger, "kasa", event) && send_message(queue_id, reply_type, order);
    }

    bool serve_order(SharedState& state, const Logger& logger, int queue_id, int register_number, OrderData order) {
        if (order.stage == OrderStage::restroom_fee && order.client > 0) {
            order.stage = OrderStage::price;
            order.amount = restroom_fee_grosze;
            return collect_payment(logger, queue_id, register_number, order, true);
        }
        order.amount = basket_price(order);
        if (order.stage != OrderStage::order || order.client <= 0 || order.amount == 0) {
            std::fprintf(stderr, "Nieprawidłowy komunikat zamówienia.\n");
            return false;
        }
        if (!reserve_basket(state, logger, order)) {
            return false;
        }

        const long reply_type = receipt_type(order.client);
        const long client_type = 2L * cash_register_count + register_number;
        if (order.stage == OrderStage::unavailable) {
            OrderData change{};
            if (!send_message(queue_id, reply_type, order)
                || !receive_message(queue_id, client_type, change)) {
                return false;
            }
            if (change.client != order.client
                || (change.stage != OrderStage::replacement && change.stage != OrderStage::cancelled)) {
                std::fprintf(stderr, "Nieprawidłowa odpowiedź na brak produktu.\n");
                return false;
            }
            if (change.stage == OrderStage::cancelled) {
                return send_message(queue_id, reply_type, change);
            }
            order = change;
            order.amount = basket_price(order);
            if (order.amount == 0) {
                std::fprintf(stderr, "Nieprawidłowy koszyk po zmianie.\n");
                return false;
            }
            if (!reserve_basket(state, logger, order)) {
                return false;
            }
            if (order.stage == OrderStage::unavailable) {
                order.stage = OrderStage::cancelled;
                return send_message(queue_id, reply_type, order);
            }
        }

        return collect_payment(logger, queue_id, register_number, order, false);
    }

    bool replace_missing_items(OrderData& order, const OrderData& available, std::mt19937& random) {
        int missing = 0;
        for (int i = 0; i < container_count; ++i) {
            if (order.basket[i] > available.basket[i]) {
                missing += order.basket[i] - available.basket[i];
                order.basket[i] = available.basket[i];
            }
        }

        while (missing > 0) {
            int candidates[container_count];
            int count = 0;
            for (int i = 0; i < container_count; ++i) {
                if (order.basket[i] < available.basket[i]) {
                    candidates[count++] = i;
                }
            }
            if (count == 0) {
                return false;
            }
            std::uniform_int_distribution<int> pick(0, count - 1);
            ++order.basket[candidates[pick(random)]];
            --missing;
        }
        return true;
    }

    bool order_and_pay(
        SharedState& state, const Logger& logger, int queue_id, int visit_number, bool priority,
        Purchase purchase, bool& paid
    ) {
        const bool restroom_fee = purchase == Purchase::restroom;
        const auto stage = restroom_fee ? OrderStage::restroom_fee : OrderStage::order;
        OrderData order{stage, getpid(), {}, 0};
        std::seed_seq seed{state.seed, static_cast<unsigned int>(visit_number)};
        std::mt19937 random(seed);
        std::uniform_int_distribution<int> items(1, max_order_items);
        std::uniform_int_distribution<int> product(0, container_count - 1);
        if (!restroom_fee) {
            const int count = items(random);
            for (int i = 0; i < count; ++i) {
                ++order.basket[product(random)];
            }
        }

        const int register_number = enqueue_order(state, logger, queue_id, order, priority);
        if (register_number == 0) {
            return false;
        }
        const long client_type = 2L * cash_register_count + register_number;
        const long reply_type = receipt_type(order.client);
        OrderData reply{};
        if (!receive_message(queue_id, reply_type, reply) || reply.client != order.client) {
            return false;
        }
        if (!restroom_fee && reply.stage == OrderStage::unavailable) {
            const bool replaced = replace_missing_items(order, reply, random);
            order.stage = replaced ? OrderStage::replacement : OrderStage::cancelled;
            if (replaced && !log_event(logger, "klient", "Zmiana koszyka: wybrano zamienniki")) {
                return false;
            }
            if (!send_message(queue_id, client_type, order)
                || !receive_message(queue_id, reply_type, reply) || reply.client != order.client) {
                return false;
            }
            if (reply.stage == OrderStage::cancelled) {
                return log_event(logger, "klient", replaced
                    ? "Rezygnacja: zamiennik już niedostępny"
                    : "Rezygnacja: brak zamiennika");
            }
        }
        const int expected_price = restroom_fee ? restroom_fee_grosze : basket_price(order);
        if (reply.stage != OrderStage::price || reply.basket != order.basket || reply.amount != expected_price) {
            std::fprintf(stderr, "Nieprawidłowa wycena zamówienia.\n");
            return false;
        }

        reply.stage = OrderStage::payment;
        const int amount = reply.amount;
        if (!send_message(queue_id, client_type, reply)
            || !receive_message(queue_id, reply_type, reply)) {
            return false;
        }
        if (reply.stage != OrderStage::receipt || reply.client != order.client || reply.amount != amount) {
            std::fprintf(stderr, "Nieprawidłowe potwierdzenie płatności.\n");
            return false;
        }
        char event[96];
        std::snprintf(event, sizeof(event), "%s: kasa=%d, kwota=%d gr",
                      restroom_fee ? "Potwierdzenie opłaty za łazienkę" : "Potwierdzenie płatności",
                      register_number, amount);
        paid = true;
        return log_event(logger, "klient", event);
    }

    bool serve_queue(SharedState& state, const Logger& logger, int queue_id, int register_number) {
        while (true) {
            OrderData order{};
            if (!take_order(state, logger, queue_id, register_number, order)) {
                return false;
            }
            if (order.stage == OrderStage::closing) {
                return true;
            }
            if (!serve_order(state, logger, queue_id, register_number, order)) {
                return false;
            }
            if (!lock_state(logger.semaphore_id)) {
                return false;
            }
            const int index = register_number - 1;
            state.cash_busy[index] = false;
            const bool finished = finish_draining(state, logger, index);
            if (!unlock_state(logger.semaphore_id) || !finished) {
                return false;
            }
        }
    }
} // namespace

bool place_order(
    SharedState& state, const Logger& logger, int queue_id, int visit_number, bool priority,
    Purchase purchase, bool& paid
) {
    paid = false;
    if (!reserve_order_slot(logger.semaphore_id)) {
        return false;
    }
    const bool success = order_and_pay(state, logger, queue_id, visit_number, priority, purchase, paid);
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

bool close_cash_registers(int queue_id, int semaphore_id) {
    const OrderData message{OrderStage::closing, 0, {}, 0};
    for (int number = 1; number <= cash_register_count; ++number) {
        if (!send_message(queue_id, number, message, IPC_NOWAIT) || !notify_cash_register(semaphore_id, number)) {
            return false;
        }
    }
    return true;
}

int control_cash_registers(SharedState& state, const Logger& logger, bool open) {
    const int lock_result = lock_cash_control(logger.semaphore_id);
    if (lock_result != 0) {
        return lock_result == -1 ? EXIT_FAILURE : 128 + lock_result;
    }

    // Kierownik trzyma już blokadę logu razem z blokadą stanu.
    Logger locked_logger = logger;
    locked_logger.semaphore_id = -1;
    const bool logged = log_event(locked_logger, "kierownik", open ? "Polecenie SIGUSR1" : "Polecenie SIGUSR2");
    const bool changed = logged && (open
        ? open_next_register(state, locked_logger, true)
        : drain_if_needed(state, locked_logger, true));
    const bool log_unlocked = unlock_log(logger.semaphore_id);
    const bool state_unlocked = unlock_state(logger.semaphore_id);
    return changed && log_unlocked && state_unlocked ? EXIT_SUCCESS : EXIT_FAILURE;
}
