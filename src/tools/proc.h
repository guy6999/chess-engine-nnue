#pragma once
// Minimal child-process wrapper (POSIX) used by the match runner and the studio
// loop: start a program with piped stdin and merged stdout/stderr, write lines,
// read lines with a timeout, and stop it together with anything it spawned.

#include <string>
#include <vector>

namespace eng::proc {

// Absolute path of the running executable, so tools can re-launch themselves.
void        set_self_path(const char* argv0);
std::string self_path();

class Process {
public:
    Process() = default;
    ~Process();
    Process(const Process&)            = delete;
    Process& operator=(const Process&) = delete;

    // args[0] is the program path. Output lines from stdout and stderr are merged.
    bool start(const std::vector<std::string>& args, const std::string& cwd = "");
    bool write_line(const std::string& line);
    // Reads one line, ending at '\n' or '\r' (progress bars), waiting up to timeoutMs
    // (negative = forever). Returns false on timeout or end of output.
    bool read_line(std::string& line, int timeoutMs);
    bool eof() const { return eof_; }
    bool started() const { return pid_ > 0; }
    // Sends SIGTERM to the child's process group, then SIGKILL after graceMs.
    void terminate(int graceMs = 2000);
    // Stops the child if running and closes the pipes, so start() can be called again.
    void reset();
    // Waits for exit and returns the exit code (128 + signal if killed).
    int wait();

private:
    int         pid_ = -1, in_ = -1, out_ = -1;
    bool        eof_ = false, reaped_ = false;
    int         status_ = 0;
    std::string buf_;
};

}  // namespace eng::proc
