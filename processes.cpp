#include "processes.h"
#include "config.h"
#include "exit_codes.h"
#include "ipc.h"
#include "logger.h"

#include <algorithm>
#include <cerrno>
#include <climits>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <sstream>
#include <vector>
#include <sys/wait.h>
#include <unistd.h>

namespace {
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
                << ", pojemności P1–P9:";
        for (const int capacity : config.containers) {
            message << ' ' << capacity;
        }
        return message.str();
    }

    void stop_children(const std::vector<pid_t>& children) {
        for (const pid_t child : children) {
            if (kill(child, SIGKILL) == -1 && errno != ESRCH) {
                std::perror("kill");
            }
        }

        for (const pid_t child : children) {
            while (waitpid(child, nullptr, 0) == -1) {
                if (errno != EINTR) {
                    std::perror("waitpid");
                    break;
                }
            }
        }
    }

    int wait_for_children(std::vector<pid_t>& children, const sigset_t& signals) {
        while (!children.empty()) {
            int status = 0;
            const pid_t child = waitpid(-1, &status, WNOHANG);
            if (child > 0) {
                children.erase(std::find(children.begin(), children.end(), child));
                if (WIFEXITED(status) && WEXITSTATUS(status) == 0) {
                    std::printf("Kierownik: PID %ld zakończony poprawnie.\n", static_cast<long>(child));
                    continue;
                }
                if (WIFEXITED(status)) {
                    std::fprintf(stderr, "Kierownik: PID %ld zakończony z kodem %d.\n",
                                 static_cast<long>(child), WEXITSTATUS(status));
                } else {
                    std::fprintf(stderr, "Kierownik: PID %ld zakończony sygnałem %d.\n",
                                 static_cast<long>(child), WTERMSIG(status));
                }
                return EXIT_FAILURE;
            }
            if (child == -1) {
                if (errno == EINTR) {
                    continue;
                }
                std::perror("waitpid");
                return EXIT_FAILURE;
            }

            const int signal = sigwaitinfo(&signals, nullptr);
            if (signal == SIGINT || signal == SIGTERM) {
                return 128 + signal;
            }
            if (signal == -1 && errno != EINTR) {
                std::perror("sigwaitinfo");
                return EXIT_FAILURE;
            }
        }
        return EXIT_SUCCESS;
    }

    bool start_children(
        const std::vector<const char*>& roles, std::vector<pid_t>& children,
        const sigset_t& previous_signals, const IpcResources& ipc, const Logger& logger
    ) {
        char shared_id[32];
        char semaphore_id[32];
        char log_fd[32];
        char log_start[32];
        std::snprintf(shared_id, sizeof(shared_id), "%d", ipc.shared_id);
        std::snprintf(semaphore_id, sizeof(semaphore_id), "%d", ipc.semaphore_id);
        std::snprintf(log_fd, sizeof(log_fd), "%d", logger.fd);
        std::snprintf(log_start, sizeof(log_start), "%lld", logger.start_ms);

        for (const char* role : roles) {
            const pid_t child = fork();
            if (child == -1) {
                std::perror("fork");
                return false;
            }
            if (child == 0) {
                if (sigprocmask(SIG_SETMASK, &previous_signals, nullptr) == -1) {
                    std::perror("sigprocmask");
                    _exit(role_start_failed);
                }
                execl(
                    "/proc/self/exe", "fast-food", "--rola", role, shared_id, semaphore_id, log_fd, log_start,
                    static_cast<char*>(nullptr)
                );
                std::perror("execl");
                _exit(role_start_failed);
            }
            children.push_back(child);
        }
        return true;
    }
} // namespace

int run_role(
    const std::string& role, const char* shared_id, const char* semaphore_id,
    const char* log_fd, const char* log_start
) {
    if (role != "kucharz" && role != "kasa" && role != "klient") {
        std::fprintf(stderr, "Nieznana rola: %s\n", role.c_str());
        return EXIT_FAILURE;
    }

    int shared_memory = -1;
    int semaphore = -1;
    if (!read_id(shared_id, shared_memory) || !read_id(semaphore_id, semaphore)) {
        std::fprintf(stderr, "Nieprawidłowe identyfikatory IPC dla roli %s.\n", role.c_str());
        return role_ipc_failed;
    }
    Logger logger;
    logger.semaphore_id = semaphore;
    if (!read_id(log_fd, logger.fd) || !read_number(log_start, logger.start_ms)) {
        std::fprintf(stderr, "Nieprawidłowe dane loggera dla roli %s.\n", role.c_str());
        return role_log_failed;
    }
    if (!log_event(logger, role.c_str(), "Start roli")) {
        close_log(logger);
        return role_log_failed;
    }

    const bool counted = count_completed_role(shared_memory, semaphore);
    const bool logged = log_event(logger, role.c_str(), counted ? "Zakończenie roli" : "Błąd IPC roli");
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
    const std::vector<const char*> roles{"kucharz", "kasa", "kasa", "kasa", "kasa", "klient"};
    std::vector<pid_t> children;
    children.reserve(roles.size());
    const std::string first_event = config_message(config);

    sigset_t signals;
    if (sigemptyset(&signals) == -1 || sigaddset(&signals, SIGCHLD) == -1
        || sigaddset(&signals, SIGINT) == -1 || sigaddset(&signals, SIGTERM) == -1) {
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
    if (create_ipc(ipc) && init_log(logger)) {
        std::printf("Kierownik: IPC shmid=%d semid=%d\n", ipc.shared_id, ipc.semaphore_id);
        std::fflush(stdout);
        logger.semaphore_id = ipc.semaphore_id;
        if (log_event(logger, "kierownik", first_event.c_str())
            && start_children(roles, children, previous_signals, ipc, logger)) {
            result = wait_for_children(children, signals);
        }
    }

    stop_children(children);
    // Po zakończeniu potomków tylko kierownik dopisuje ostatnie wpisy.
    logger.semaphore_id = -1;
    if (result == EXIT_SUCCESS) {
        char event[64];
        std::snprintf(event, sizeof(event), "wspólny licznik = %d", ipc.state->completed_roles);
        std::printf("Kierownik: %s\n", event);
        if (!log_event(logger, "kierownik", event)) {
            result = EXIT_FAILURE;
        }
    }

    const bool removed = remove_ipc(ipc);
    if (!removed && result == EXIT_SUCCESS) {
        result = EXIT_FAILURE;
    }
    if (logger.fd != -1) {
        char event[96];
        std::snprintf(event, sizeof(event), "%s. Kod zakończenia: %d",
                      removed ? "Usunięto zasoby IPC" : "Błąd sprzątania IPC", result);
        const bool logged = log_event(logger, "kierownik", event);
        const bool closed = close_log(logger);
        if ((!logged || !closed) && result == EXIT_SUCCESS) {
            result = EXIT_FAILURE;
        }
    }

    if (sigprocmask(SIG_SETMASK, &previous_signals, nullptr) == -1) {
        std::perror("sigprocmask");
        return EXIT_FAILURE;
    }
    return result;
}
