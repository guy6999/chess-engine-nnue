#pragma once
#include <cstdint>
#include <string_view>

#include "position.h"

namespace eng {

std::uint64_t perft(Position& pos, int depth);
// Prints per-move node counts ("divide"), totals and NPS. Returns total nodes.
std::uint64_t perft_divide(Position& pos, int depth);
// Runs the built-in reference suite. Returns number of failures.
int perft_suite(int maxDepthCap, bool fullValidation);

}  // namespace eng
