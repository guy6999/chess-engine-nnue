#include "output.h"

#include <cstdio>
#include <mutex>

namespace eng::io {

namespace {
std::mutex g_mutex;
}

void println(std::string_view line) {
    std::lock_guard lock(g_mutex);
    std::fwrite(line.data(), 1, line.size(), stdout);
    std::fputc('\n', stdout);
    std::fflush(stdout);
}

}  // namespace eng::io
