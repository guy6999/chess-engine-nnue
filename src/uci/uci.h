#pragma once

namespace eng {

constexpr const char* ENGINE_NAME   = "Halcyon";
constexpr const char* ENGINE_AUTHOR = "the Halcyon developers";

// Runs the UCI protocol loop on stdin/stdout. Returns the process exit code.
int uci_loop();

// Deterministic fixed-depth bench. Prints total nodes and NPS.
int run_bench(int depth, int threads, int hashMb);

}  // namespace eng
