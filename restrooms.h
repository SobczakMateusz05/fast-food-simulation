#pragma once

#include <array>

struct SharedState;
struct Logger;

enum class Restroom { women, men, accessible };
constexpr std::array<int, 3> restroom_limits{3, 4, 1};

bool use_restroom(SharedState& state, const Logger& logger, Restroom restroom, bool paid_fee);
