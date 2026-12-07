#include "config.h"

#include <algorithm>
#include <cerrno>
#include <climits>
#include <cstdio>
#include <cstdlib>
#include <map>
#include <random>
#include <sstream>
#include <stdexcept>
#include <sys/resource.h>

namespace {

    const int default_process_limit = 16;
    const int minimum_process_limit = 7;

    bool only_digits(const std::string& text) {
        return !text.empty() && text.find_first_not_of("0123456789") == std::string::npos;
    }

    unsigned long long read_integer(
        const std::string& text,
        const std::string& name,
        unsigned long long minimum = 1,
        unsigned long long maximum = INT_MAX
    ) {
        errno = 0;
        const auto value = std::strtoull(text.c_str(), nullptr, 10);
        if (errno == ERANGE || !only_digits(text) || value < minimum || value > maximum) {
            throw std::invalid_argument(
                name + ": podaj liczbę całkowitą od "
                + std::to_string(minimum) + " do " + std::to_string(maximum) + "."
            );
        }
        return value;
    }

    void check_time(const std::string& time, const std::string& option) {
        if (time.size() == 5 && time[2] == ':') {
            const std::string hours = time.substr(0, 2);
            const std::string minutes = time.substr(3);
            if (only_digits(hours) && only_digits(minutes) && hours <= "23" && minutes <= "59") {
                return;
            }
        }
        throw std::invalid_argument(option + ": podaj godzinę od 00:00 do 23:59 w formacie HH:MM.");
    }

    std::array<int, container_count> read_containers(const std::string& text) {
        if (std::count(text.begin(), text.end(), ',') != container_count - 1) {
            throw std::invalid_argument("--pojemniki: podaj dokładnie dziewięć wartości oddzielonych przecinkami.");
        }

        std::array<int, container_count> containers{};
        std::istringstream input(text);
        for (int i = 0; i < container_count; ++i) {
            std::string value;
            std::getline(input, value, ',');
            const std::string name = "--pojemniki (P" + std::to_string(i + 1) + ")";
            containers[i] = static_cast<int>(read_integer(value, name));
        }
        return containers;
    }

    int resolve_process_limit(std::optional<int> requested, rlim_t account_limit) {
        const int budget = requested.value_or(default_process_limit);
        if (account_limit == RLIM_INFINITY || account_limit >= static_cast<rlim_t>(budget)) {
            return budget;
        }
        if (account_limit < static_cast<rlim_t>(minimum_process_limit)) {
            throw std::invalid_argument(
                "Limit procesów konta (" + std::to_string(account_limit)
                + ") jest niższy niż wymagane minimum 7."
            );
        }
        if (requested) {
            throw std::invalid_argument(
                "--limit-procesow przekracza limit konta ("
                + std::to_string(account_limit) + ")."
            );
        }
        return static_cast<int>(account_limit);
    }

} // namespace

std::optional<Config> read_config(int argc, char* argv[]) {
    std::map<std::string, std::string> options{
        {"--tp", ""},
        {"--tk", ""},
        {"--limit-lokalu", ""},
        {"--pojemniki", ""},
        {"--wizyty", ""},
        {"--limit-procesow", ""},
        {"--seed", ""},
    };

    for (int i = 1; i < argc; i += 2) {
        const std::string name = argv[i];
        const auto option = options.find(name);
        if (option == options.end()) {
            throw std::invalid_argument("Nieznany argument: " + name);
        }
        if (!option->second.empty()) {
            throw std::invalid_argument("Opcję " + name + " podano więcej niż raz.");
        }
        const std::string value = i + 1 < argc ? argv[i + 1] : "";
        if (value.empty() || value.substr(0, 2) == "--") {
            throw std::invalid_argument("Brakuje wartości dla opcji " + name + ".");
        }
        option->second = value;
    }

    for (const char* name : {"--tp", "--tk", "--limit-lokalu", "--pojemniki", "--wizyty"}) {
        if (options.at(name).empty()) {
            throw std::invalid_argument("Brakuje wymaganej opcji " + std::string(name) + ".");
        }
    }

    Config config;
    config.opening_time = options.at("--tp");
    config.closing_time = options.at("--tk");
    check_time(config.opening_time, "--tp");
    check_time(config.closing_time, "--tk");
    if (config.opening_time >= config.closing_time) {
        throw std::invalid_argument("--tk musi być późniejsze niż --tp w obrębie jednego dnia.");
    }

    config.capacity = static_cast<int>(read_integer(options.at("--limit-lokalu"), "--limit-lokalu"));
    config.containers = read_containers(options.at("--pojemniki"));
    config.visits = static_cast<int>(read_integer(options.at("--wizyty"), "--wizyty"));

    std::optional<int> requested_budget;
    const auto& budget = options.at("--limit-procesow");
    if (!budget.empty()) {
        requested_budget = static_cast<int>(
            read_integer(budget, "--limit-procesow", minimum_process_limit)
        );
    }

    const auto& seed = options.at("--seed");
    if (!seed.empty()) {
        config.seed = static_cast<std::uint32_t>(read_integer(seed, "--seed", 0, UINT32_MAX));
    }

    struct rlimit account_limit{};
    if (getrlimit(RLIMIT_NPROC, &account_limit) == -1) {
        std::perror("getrlimit(RLIMIT_NPROC)");
        return std::nullopt;
    }
    config.process_limit = resolve_process_limit(requested_budget, account_limit.rlim_cur);
    if (seed.empty()) {
        config.seed = std::random_device{}();
    }
    return config;
}
