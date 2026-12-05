#pragma once
// Thread-safe line output: every line is written under one mutex and flushed.

#include <string_view>

namespace eng::io {

void println(std::string_view line);

}  // namespace eng::io
