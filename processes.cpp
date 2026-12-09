#include "processes.h"
#include "exit_codes.h"
#include "ipc.h"

#include <algorithm>
#include <cerrno>
#include <climits>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <vector>
#include <sys/wait.h>
#include <unistd.h>

namespace {
    bool read_ipc_id(const char* text, int& id) {
        char* end = nullptr;
        errno = 0;
        const long value = std::strtol(text, &end, 10);
        if (text[0] < '0' || text[0] > '9' || *end != '\0'
            || errno == ERANGE || value < 0 || value > INT_MAX) {
            return false;
        }
        id = static_cast<int>(value);
        return true;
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

    bool start_children(const std::vector<const char*>& roles, std::vector<pid_t>& children,
                        const sigset_t& previous_signals, const IpcResources& ipc) {
        char shared_id[32];
        char semaphore_id[32];
        std::snprintf(shared_id, sizeof(shared_id), "%d", ipc.shared_id);
        std::snprintf(semaphore_id, sizeof(semaphore_id), "%d", ipc.semaphore_id);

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
                    "/proc/self/exe", "fast-food", "--rola", role, shared_id, semaphore_id,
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

int run_role(const std::string& role, const char* shared_id, const char* semaphore_id) {
    if (role != "kucharz" && role != "kasa" && role != "klient") {
        std::fprintf(stderr, "Nieznana rola: %s\n", role.c_str());
        return EXIT_FAILURE;
    }

    int shared_memory = -1;
    int semaphore = -1;
    if (!read_ipc_id(shared_id, shared_memory) || !read_ipc_id(semaphore_id, semaphore)) {
        std::fprintf(stderr, "Nieprawidłowe identyfikatory IPC dla roli %s.\n", role.c_str());
        return role_ipc_failed;
    }
    if (!count_completed_role(shared_memory, semaphore)) {
        return role_ipc_failed;
    }

    std::printf("Rola: %s, PID: %ld\n", role.c_str(), static_cast<long>(getpid()));
    return EXIT_SUCCESS;
}

int run_restaurant() {
    const std::vector<const char*> roles{"kucharz", "kasa", "kasa", "kasa", "kasa", "klient"};
    std::vector<pid_t> children;
    children.reserve(roles.size());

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
    int result = EXIT_FAILURE;
    if (create_ipc(ipc)) {
        std::printf("Kierownik: IPC shmid=%d semid=%d\n", ipc.shared_id, ipc.semaphore_id);
        std::fflush(stdout);
        if (start_children(roles, children, previous_signals, ipc)) {
            result = wait_for_children(children, signals);
            if (result == EXIT_SUCCESS) {
                std::printf("Kierownik: wspólny licznik = %d\n", ipc.state->completed_roles);
            }
        }
    }
    stop_children(children);
    if (!remove_ipc(ipc) && result == EXIT_SUCCESS) {
        result = EXIT_FAILURE;
    }

    if (sigprocmask(SIG_SETMASK, &previous_signals, nullptr) == -1) {
        std::perror("sigprocmask");
        return EXIT_FAILURE;
    }
    return result;
}
