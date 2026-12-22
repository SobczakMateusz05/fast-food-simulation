#pragma once

struct Logger;

bool visit_restaurant(
    int shared_id, const Logger& logger, int group, long long closing_ms, int queue_id, int visit_number,
    bool priority
);
