#include "tools/proc.h"

#ifndef _WIN32
    #include <cerrno>
    #include <climits>
    #include <csignal>
    #include <cstdlib>
    #include <cstring>
    #include <fcntl.h>
    #include <poll.h>
    #include <sys/types.h>
    #include <sys/wait.h>
    #include <unistd.h>
    #include <chrono>
    #include <thread>
    #ifdef __APPLE__
        #include <mach-o/dyld.h>
    #endif
#endif

namespace eng::proc {

namespace {
std::string g_self;
}

void set_self_path(const char* argv0) {
#if defined(__linux__)
    char    buf[PATH_MAX];
    ssize_t n = readlink("/proc/self/exe", buf, sizeof(buf) - 1);
    if (n > 0) {
        buf[n] = 0;
        g_self = buf;
        return;
    }
#elif defined(__APPLE__)
    char     buf[PATH_MAX];
    uint32_t size = sizeof(buf);
    if (_NSGetExecutablePath(buf, &size) == 0) {
        char real[PATH_MAX];
        g_self = realpath(buf, real) ? real : buf;
        return;
    }
#endif
#ifndef _WIN32
    char real[PATH_MAX];
    g_self = argv0 && realpath(argv0, real) ? real : (argv0 ? argv0 : "engine");
#else
    g_self = argv0 ? argv0 : "engine";
#endif
}

std::string self_path() { return g_self; }

#ifndef _WIN32

Process::~Process() { reset(); }

void Process::reset() {
    if (pid_ > 0 && !reaped_) terminate(500);
    if (in_ >= 0) close(in_);
    if (out_ >= 0) close(out_);
    pid_ = in_ = out_ = -1;
    eof_ = reaped_ = false;
    buf_.clear();
}

bool Process::start(const std::vector<std::string>& args, const std::string& cwd) {
    reset();
    if (args.empty()) return false;
    int inPipe[2], outPipe[2];
    if (pipe(inPipe) != 0) return false;
    if (pipe(outPipe) != 0) {
        close(inPipe[0]), close(inPipe[1]);
        return false;
    }
    const pid_t pid = fork();
    if (pid < 0) {
        close(inPipe[0]), close(inPipe[1]), close(outPipe[0]), close(outPipe[1]);
        return false;
    }
    if (pid == 0) {
        setpgid(0, 0);  // own process group: terminate() stops grandchildren too
        dup2(inPipe[0], STDIN_FILENO);
        dup2(outPipe[1], STDOUT_FILENO);
        dup2(outPipe[1], STDERR_FILENO);
        close(inPipe[0]), close(inPipe[1]), close(outPipe[0]), close(outPipe[1]);
        if (!cwd.empty() && chdir(cwd.c_str()) != 0) _exit(127);
        std::vector<char*> argv;
        for (const auto& a : args) argv.push_back(const_cast<char*>(a.c_str()));
        argv.push_back(nullptr);
        execv(argv[0], argv.data());
        _exit(127);
    }
    setpgid(pid, pid);
    close(inPipe[0]);
    close(outPipe[1]);
    pid_ = pid, in_ = inPipe[1], out_ = outPipe[0];
    fcntl(out_, F_SETFL, fcntl(out_, F_GETFL) | O_NONBLOCK);
    eof_ = reaped_ = false;
    buf_.clear();
    return true;
}

bool Process::write_line(const std::string& line) {
    if (in_ < 0) return false;
    std::string s = line + "\n";
    const char* p = s.data();
    std::size_t n = s.size();
    while (n) {
        const ssize_t w = ::write(in_, p, n);
        if (w < 0) {
            if (errno == EINTR) continue;
            return false;
        }
        p += w, n -= std::size_t(w);
    }
    return true;
}

bool Process::read_line(std::string& line, int timeoutMs) {
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeoutMs < 0 ? 0 : timeoutMs);
    for (;;) {
        const std::size_t nl = buf_.find_first_of("\r\n");
        if (nl != std::string::npos) {
            line = buf_.substr(0, nl);
            buf_.erase(0, nl + 1);
            return true;
        }
        if (eof_) {
            if (buf_.empty()) return false;
            line.swap(buf_);
            buf_.clear();
            return true;
        }
        int wait = -1;
        if (timeoutMs >= 0) {
            const auto left = std::chrono::duration_cast<std::chrono::milliseconds>(deadline - std::chrono::steady_clock::now()).count();
            if (left <= 0) return false;
            wait = int(left);
        }
        pollfd pfd{out_, POLLIN, 0};
        const int r = poll(&pfd, 1, wait);
        if (r < 0) {
            if (errno == EINTR) continue;
            eof_ = true;
            continue;
        }
        if (r == 0) return false;
        char          tmp[4096];
        const ssize_t n = ::read(out_, tmp, sizeof(tmp));
        if (n > 0) buf_.append(tmp, std::size_t(n));
        else if (n == 0 || (errno != EAGAIN && errno != EINTR)) eof_ = true;
    }
}

void Process::terminate(int graceMs) {
    if (pid_ <= 0 || reaped_) return;
    kill(-pid_, SIGTERM);
    for (int waited = 0; waited < graceMs; waited += 20) {
        if (waitpid(pid_, &status_, WNOHANG) == pid_) {
            reaped_ = true;
            return;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
    }
    kill(-pid_, SIGKILL);
    waitpid(pid_, &status_, 0);
    reaped_ = true;
}

int Process::wait() {
    if (pid_ <= 0) return -1;
    if (!reaped_) {
        while (waitpid(pid_, &status_, 0) < 0 && errno == EINTR) {}
        reaped_ = true;
    }
    if (WIFEXITED(status_)) return WEXITSTATUS(status_);
    if (WIFSIGNALED(status_)) return 128 + WTERMSIG(status_);
    return -1;
}

#else  // _WIN32: the studio and match runner are POSIX-only (use WSL on Windows)

Process::~Process() = default;
bool Process::start(const std::vector<std::string>&, const std::string&) { return false; }
bool Process::write_line(const std::string&) { return false; }
bool Process::read_line(std::string&, int) { return false; }
void Process::terminate(int) {}
void Process::reset() {}
int  Process::wait() { return -1; }

#endif

}  // namespace eng::proc
