#include "processes.h"
#include "config.h"
#include "exit_codes.h"
#include "ipc.h"
#include "kitchen.h"
#include "logger.h"
#include "orders.h"
#include "timing.h"
#include "visits.h"

#include <algorithm>
#include <cerrno>
#include <climits>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <new>
#include <random>
#include <sstream>
#include <vector>
#include <sys/wait.h>
#include <unistd.h>

namespace {
    constexpr long long simulated_minute_ms = 10;

    bool read_number(const char* text, long long& number) {
        char* end = nullptr;
        errno = 0;
        const long long value = std::strtoll(text, &end, 10);
        if (text[0] < '0' || text[0] > '9' || *end != '\0' || errno == ERANGE) {
            return false;
        }
        number = value;
        return true;
    }

    bool read_id(const char* text, int& id) {
        long long value = 0;
        if (!read_number(text, value) || value > INT_MAX) {
            return false;
        }
        id = static_cast<int>(value);
        return true;
    }

    std::string config_message(const Config& config) {
        std::ostringstream message;
        message << "Start symulacji. Godziny=" << config.opening_time << "–" << config.closing_time
                << ", limit lokalu=" << config.capacity << ", wizyty=" << config.visits
                << ", limit procesów=" << config.process_limit << ", ziarno=" << config.seed
                << ", skala czasu=" << simulated_minute_ms << " ms/min, pojemności P1–P9:";
        for (const int capacity : config.containers) {
            message << ' ' << capacity;
        }
        return message.str();
    }

    bool stop_children(const std::vector<pid_t>& children) {
        bool stopped = true;
        for (const pid_t child : children) {
            if (kill(child, SIGKILL) == -1 && errno != ESRCH) {
                std::perror("kill");
                stopped = false;
            }
        }

        for (const pid_t child : children) {
            while (waitpid(child, nullptr, 0) == -1) {
                if (errno != EINTR) {
                    std::perror("waitpid");
                    stopped = false;
                    break;
                }
            }
        }
        return stopped;
    }

    int reap_children(std::vector<pid_t>& children) {
        while (!children.empty()) {
            int status = 0;
            const pid_t child = waitpid(-1, &status, WNOHANG);
            if (child == 0) {
                break;
            }
            if (child == -1) {
                if (errno == EINTR) {
                    continue;
                }
                std::perror("waitpid");
                return EXIT_FAILURE;
            }

            children.erase(std::find(children.begin(), children.end(), child));
            if (WIFEXITED(status) && WEXITSTATUS(status) == 0) {
                std::printf("Kierownik: PID %ld zakończony poprawnie.\n", static_cast<long>(child));
            } else {
                if (WIFEXITED(status)) {
                    std::fprintf(stderr, "Kierownik: PID %ld zakończony z kodem %d.\n",
                                 static_cast<long>(child), WEXITSTATUS(status));
                } else {
                    const int signal = WTERMSIG(status);
                    if (signal == SIGINT || signal == SIGTERM) {
                        return 128 + signal;
                    }
                    std::fprintf(stderr, "Kierownik: PID %ld zakończony sygnałem %d.\n",
                                 static_cast<long>(child), signal);
                }
                return EXIT_FAILURE;
            }
        }
        return EXIT_SUCCESS;
    }

    struct ChildContext {
        const sigset_t& previous_signals;
        const IpcResources& ipc;
        const Logger& logger;
        long long closing_ms;
    };

    bool start_child(
        const char* role, int number, int visit, std::vector<pid_t>& children, const ChildContext& context
    ) {
        char shared_id[32];
        char semaphore_id[32];
        char log_fd[32];
        char log_start[32];
        char closing[32];
        char role_number[32];
        char queue_id[32];
        char visit_number[32];
        std::snprintf(shared_id, sizeof(shared_id), "%d", context.ipc.shared_id);
        std::snprintf(semaphore_id, sizeof(semaphore_id), "%d", context.ipc.semaphore_id);
        std::snprintf(log_fd, sizeof(log_fd), "%d", context.logger.fd);
        std::snprintf(log_start, sizeof(log_start), "%lld", context.logger.start_ms);
        std::snprintf(closing, sizeof(closing), "%lld", context.closing_ms);
        std::snprintf(role_number, sizeof(role_number), "%d", number);
        std::snprintf(queue_id, sizeof(queue_id), "%d", context.ipc.queue_id);
        std::snprintf(visit_number, sizeof(visit_number), "%d", visit);

        // Zostaw miejsce na PID przed fork, żeby po uruchomieniu móc go od razu zapisać.
        try {
            children.push_back(0);
        } catch (const std::bad_alloc&) {
            std::fprintf(stderr, "Brak pamięci na zapis PID potomka.\n");
            return false;
        }
        const pid_t child = fork();
        if (child == -1) {
            std::perror("fork");
            children.pop_back();
            return false;
        }
        if (child == 0) {
            if (sigprocmask(SIG_SETMASK, &context.previous_signals, nullptr) == -1) {
                std::perror("sigprocmask");
                _exit(role_start_failed);
            }
            execl(
                "/proc/self/exe", "fast-food", "--rola", role, shared_id, semaphore_id,
                log_fd, log_start, closing, role_number, queue_id, visit_number, static_cast<char*>(nullptr)
            );
            std::perror("execl");
            _exit(role_start_failed);
        }
        children.back() = child;
        return true;
    }

    int minutes_since_midnight(const std::string& time) {
        return std::stoi(time.substr(0, 2)) * 60 + std::stoi(time.substr(3));
    }

    long long next_arrival(const ChildContext& context, const Config& config, int index, std::mt19937& random) {
        // Każda wizyta ma osobny przedział dnia i losowy moment w jego obrębie.
        const long long duration = context.closing_ms - context.logger.start_ms;
        const long long first = duration * index / config.visits;
        const long long last = duration * (index + 1LL) / config.visits;
        std::uniform_int_distribution<long long> delay(first, std::max(first, last - 1));
        return context.logger.start_ms + delay(random);
    }

    int run_visits(const Config& config, std::vector<pid_t>& children, const sigset_t& signals,
                   const ChildContext& context, int& launched) {
        std::mt19937 random(config.seed);
        std::uniform_int_distribution<int> group_size(1, std::min(max_group_size, config.capacity));
        long long next = next_arrival(context, config, launched, random);
        bool cash_registers_closed = false;

        for (;;) {
            const int child_result = reap_children(children);
            if (child_result != EXIT_SUCCESS) {
                return child_result;
            }
            const long long now = monotonic_ms();
            if (now == -1) {
                return EXIT_FAILURE;
            }

            int signal;
            if (now >= context.closing_ms) {
                // Po Tk zostaw kasy czynne, aż wszyscy wpuszczeni klienci skończą.
                if (!cash_registers_closed && children.size() == cash_register_count) {
                    if (!close_cash_registers(context.ipc.queue_id, context.ipc.semaphore_id)) {
                        return EXIT_FAILURE;
                    }
                    cash_registers_closed = true;
                }
                if (children.empty()) {
                    return EXIT_SUCCESS;
                }
                signal = sigwaitinfo(&signals, nullptr);
            } else {
                const bool can_launch = launched < config.visits
                    && children.size() < static_cast<std::size_t>(config.process_limit - 1);
                const bool arrival_due = can_launch && now >= next;
                const long long deadline = can_launch ? next : context.closing_ms;
                const timespec remaining = milliseconds(std::max(0LL, deadline - now));
                signal = sigtimedwait(&signals, nullptr, &remaining);
                if (arrival_due && signal == -1 && errno == EAGAIN) {
                    if (!start_child("klient", group_size(random), launched + 1, children, context)) {
                        return EXIT_FAILURE;
                    }
                    ++launched;
                    if (launched < config.visits) {
                        next = next_arrival(context, config, launched, random);
                    }
                    continue;
                }
            }

            if (signal == SIGINT || signal == SIGTERM) {
                return 128 + signal;
            }
            if ((signal == SIGUSR1 || signal == SIGUSR2) && !cash_registers_closed) {
                const int control_result = control_cash_registers(*context.ipc.state, context.logger, signal == SIGUSR1);
                if (control_result != EXIT_SUCCESS) {
                    return control_result;
                }
            }
            if (signal == -1 && errno != EINTR && errno != EAGAIN) {
                std::perror("sigwaitinfo/sigtimedwait");
                return EXIT_FAILURE;
            }
        }
    }
} // namespace

int run_role(
    const std::string& role, const char* shared_id, const char* semaphore_id,
    const char* log_fd, const char* log_start, const char* closing, const char* role_number,
    const char* queue_id, const char* visit_number
) {
    if (role != "kucharz" && role != "kasa" && role != "klient") {
        std::fprintf(stderr, "Nieznana rola: %s\n", role.c_str());
        return EXIT_FAILURE;
    }

    int shared_memory = -1;
    int semaphore = -1;
    int queue = -1;
    if (!read_id(shared_id, shared_memory) || !read_id(semaphore_id, semaphore) || !read_id(queue_id, queue)) {
        std::fprintf(stderr, "Nieprawidłowe identyfikatory IPC dla roli %s.\n", role.c_str());
        return role_ipc_failed;
    }
    Logger logger;
    logger.semaphore_id = semaphore;
    if (!read_id(log_fd, logger.fd) || !read_number(log_start, logger.start_ms)) {
        std::fprintf(stderr, "Nieprawidłowe dane loggera dla roli %s.\n", role.c_str());
        return role_log_failed;
    }
    long long closing_ms = 0;
    int number = 0;
    int visit = 0;
    if (!read_number(closing, closing_ms) || closing_ms <= logger.start_ms
        || !read_id(role_number, number) || !read_id(visit_number, visit)
        || (role == "klient" && (number < 1 || number > max_group_size || visit < 1))
        || (role == "kasa" && (number < 1 || number > cash_register_count))
        || (role == "kucharz" && number != 0)) {
        std::fprintf(stderr, "Nieprawidłowe dane wizyty dla roli %s.\n", role.c_str());
        return role_start_failed;
    }
    if (!log_event(logger, role.c_str(), "Start roli")) {
        close_log(logger);
        return role_log_failed;
    }

    bool finished;
    if (role == "kucharz") {
        finished = run_kitchen(shared_memory, logger, closing_ms);
    } else if (role == "klient") {
        // Każda rozpoczęta wizyta o numerze podzielnym przez 101 ma pierwszeństwo.
        const bool priority = visit % 101 == 0;
        finished = (!priority || log_event(logger, "klient", "Klient z pierwszeństwem"))
            && visit_restaurant(shared_memory, logger, number, closing_ms, queue, visit, priority);
    } else {
        finished = run_cash_register(shared_memory, logger, queue, number);
    }
    const bool counted = finished && count_completed_role(shared_memory, semaphore);
    const bool logged = log_event(logger, role.c_str(), counted ? "Zakończenie roli" : "Błąd wykonania roli");
    const bool closed = close_log(logger);
    if (!counted) {
        return role_ipc_failed;
    }
    if (!logged || !closed) {
        return role_log_failed;
    }

    std::printf("Rola: %s, PID: %ld\n", role.c_str(), static_cast<long>(getpid()));
    return EXIT_SUCCESS;
}

int run_restaurant(const Config& config) {
    std::vector<pid_t> children;
    children.reserve(cash_register_count + 1);
    const std::string first_event = config_message(config);
    const int minutes = minutes_since_midnight(config.closing_time) - minutes_since_midnight(config.opening_time);

    sigset_t signals;
    if (sigemptyset(&signals) == -1 || sigaddset(&signals, SIGCHLD) == -1
        || sigaddset(&signals, SIGINT) == -1 || sigaddset(&signals, SIGTERM) == -1
        || sigaddset(&signals, SIGUSR1) == -1 || sigaddset(&signals, SIGUSR2) == -1) {
        std::perror("sigemptyset/sigaddset");
        return EXIT_FAILURE;
    }
    sigset_t previous_signals;
    if (sigprocmask(SIG_BLOCK, &signals, &previous_signals) == -1) {
        std::perror("sigprocmask");
        return EXIT_FAILURE;
    }

    IpcResources ipc;
    Logger logger;
    int result = EXIT_FAILURE;
    int launched = 0;
    if (create_ipc(ipc, config) && init_log(logger)) {
        std::printf("Kierownik: IPC shmid=%d semid=%d msgid=%d\n", ipc.shared_id, ipc.semaphore_id, ipc.queue_id);
        std::fflush(stdout);
        logger.semaphore_id = ipc.semaphore_id;
        const ChildContext context{previous_signals, ipc, logger, logger.start_ms + minutes * simulated_minute_ms};
        bool started = log_event(logger, "kierownik", first_event.c_str())
            && start_child("kucharz", 0, 0, children, context);
        for (int number = 1; started && number <= cash_register_count; ++number) {
            started = start_child("kasa", number, 0, children, context);
        }
        if (started) {
            result = run_visits(config, children, signals, context, launched);
        }
    }

    const bool stopped = stop_children(children);
    // Po zakończeniu potomków tylko kierownik dopisuje ostatnie wpisy.
    logger.semaphore_id = -1;
    const bool evacuation = result == 128 + SIGINT;
    if (evacuation && logger.fd != -1) {
        log_event(logger, "kierownik", "Ewakuacja: polecenie SIGINT");
    }
    if (!stopped && result == EXIT_SUCCESS) {
        result = EXIT_FAILURE;
    }
    if (result == EXIT_SUCCESS) {
        char event[128];
        std::snprintf(event, sizeof(event), "Przyjścia: zaplanowane=%d, uruchomione=%d", config.visits, launched);
        const bool logged_arrivals = log_event(logger, "kierownik", event);
        std::snprintf(event, sizeof(event), "wspólny licznik = %lld", ipc.state->completed_roles);
        std::printf("Kierownik: %s\n", event);
        if (!log_event(logger, "kierownik", event) || !logged_arrivals || ipc.state->people_inside != 0) {
            result = EXIT_FAILURE;
        }
    }

    const bool removed = remove_ipc(ipc);
    if (!removed && result == EXIT_SUCCESS) {
        result = EXIT_FAILURE;
    }
    if (logger.fd != -1) {
        if (evacuation) {
            log_event(logger, "kierownik", stopped && removed
                ? "Ewakuacja zakończona: procesy zatrzymane, zasoby usunięte"
                : "Ewakuacja zakończona z błędem sprzątania");
        }
        char event[96];
        std::snprintf(event, sizeof(event), "%s. Kod zakończenia: %d",
                      removed ? "Usunięto zasoby IPC" : "Błąd sprzątania IPC", result);
        const bool logged = log_event(logger, "kierownik", event);
        const bool closed = close_log(logger);
        if ((!logged || !closed) && result == EXIT_SUCCESS) {
            result = EXIT_FAILURE;
        }
    }

    return result;
}
