#pragma once

#include <array>
#include <cstdint>
#include <optional>
#include <string>

constexpr int container_count = 9;

struct Config {
    std::string opening_time;
    std::string closing_time;
    int capacity = 0;
    std::array<int, container_count> containers{};
    int visits = 0;
    int process_limit = 0;
    std::uint32_t seed = 0;
};

std::optional<Config> read_config(int argc, char* argv[]);
