#include "processes.h"
#include "exit_codes.h"

#include <algorithm>
#include <cerrno>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <vector>
#include <sys/wait.h>
#include <unistd.h>

namespace {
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
} // namespace

int run_role(const std::string& role) {
    if (role != "kucharz" && role != "kasa" && role != "klient") {
        std::fprintf(stderr, "Nieznana rola: %s\n", role.c_str());
        return EXIT_FAILURE;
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

    int result = EXIT_SUCCESS;
    for (const char* role : roles) {
        const pid_t child = fork();
        if (child == -1) {
            std::perror("fork");
            result = EXIT_FAILURE;
            break;
        }
        if (child == 0) {
            if (sigprocmask(SIG_SETMASK, &previous_signals, nullptr) == -1) {
                std::perror("sigprocmask");
                _exit(role_start_failed);
            }
            execl("/proc/self/exe", "fast-food", "--rola", role, static_cast<char*>(nullptr));
            std::perror("execl");
            _exit(role_start_failed);
        }
        children.push_back(child);
    }

    if (result == EXIT_SUCCESS) {
        result = wait_for_children(children, signals);
    }
    stop_children(children);

    if (sigprocmask(SIG_SETMASK, &previous_signals, nullptr) == -1) {
        std::perror("sigprocmask");
        return EXIT_FAILURE;
    }
    return result;
}
