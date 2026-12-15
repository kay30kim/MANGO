// Operating-system pieces the studio needs, for Windows (MinGW-w64) and POSIX: child processes with
// pipes, a TCP listener for the local UI, a blocking line queue, clocks and small file helpers.
#pragma once
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <filesystem>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <vector>

namespace sys {

namespace fs = std::filesystem;
using Clock = std::chrono::steady_clock;

double secs_since(Clock::time_point t);
void sleep_s(double s);
uint64_t now_unix();

// One end of a pipe to or from a child process.
class Pipe {
public:
    explicit Pipe(intptr_t h) : h_(h) {}
    ~Pipe();
    Pipe(const Pipe &) = delete;
    Pipe &operator=(const Pipe &) = delete;
    // Reads up to n bytes; 0 at end of file or on error.
    size_t read(char *buf, size_t n);
    bool write_all(const std::string &s);
    void close();

private:
    intptr_t h_;
};

// Reads a pipe line by line (without the line end). Returns false at end of file.
class LineReader {
public:
    explicit LineReader(std::unique_ptr<Pipe> p) : p_(std::move(p)) {}
    bool next(std::string &line);
    std::string rest();  // everything until end of file

private:
    std::unique_ptr<Pipe> p_;
    std::string buf_;
    bool eof_ = false;
};

enum class Stdio { Inherit, Null, Piped };

struct SpawnOptions {
    Stdio in = Stdio::Inherit, out = Stdio::Inherit, err = Stdio::Inherit;
    std::vector<std::string> env_remove;  // variables the child must not see
};

class Child {
public:
    static std::unique_ptr<Child> spawn(const std::vector<std::string> &argv, const SpawnOptions &o, std::string *error);
    ~Child();
    std::unique_ptr<Pipe> take_stdin() { return std::move(in_); }
    std::unique_ptr<Pipe> take_stdout() { return std::move(out_); }
    std::unique_ptr<Pipe> take_stderr() { return std::move(err_); }
    // Exit code if the child has ended (without waiting).
    std::optional<int> try_wait();
    int wait();
    void kill();

private:
    Child() = default;
    intptr_t proc_ = 0;  // HANDLE on Windows, pid on POSIX
    std::optional<int> code_;
    std::unique_ptr<Pipe> in_, out_, err_;
};

// Runs a program to completion and returns its exit code and output (stdout then stderr).
struct RunResult { bool started = false; int code = -1; std::string out, err; };
RunResult run(const std::vector<std::string> &argv, const std::string &input = "", bool input_piped = false);

// A connected TCP socket (the UI's requests).
class Socket {
public:
    explicit Socket(intptr_t s) : s_(s) {}
    // Connects to host:port (IPv4, IPv6 or a name); nullptr and *error when it cannot.
    static std::unique_ptr<Socket> connect(const std::string &addr, std::string *error);
    ~Socket();
    Socket(const Socket &) = delete;
    Socket &operator=(const Socket &) = delete;
    void set_timeouts(int read_s, int write_s);
    // Up to n bytes; 0 at end, -1 on error or timeout.
    long read(char *buf, size_t n);
    bool write_all(const std::string &s);

private:
    intptr_t s_;
};

class Listener {
public:
    // Binds host:port or, when that fails (Windows reserves whole port ranges), the next 49 ports.
    static std::unique_ptr<Listener> bind(const std::string &addr, std::string *error);
    ~Listener();
    std::unique_ptr<Socket> accept();
    std::string local_addr() const { return addr_; }

private:
    intptr_t s_ = -1;
    std::string addr_;
};

// A queue of lines between threads: the link's command writer, an advisor's answers.
class LineQueue {
public:
    // False once the consumer has gone (close_consumer).
    bool send(std::string line);
    // Waits for the next line. False when the producer closed the queue and it is empty.
    bool recv(std::string &line);
    // Waits at most `timeout`; 1 = line, 0 = timeout, -1 = closed and empty.
    int recv_for(std::string &line, std::chrono::milliseconds timeout);
    std::optional<std::string> try_recv();
    void close();           // no more lines will be sent
    void close_consumer();  // nobody reads any more
    bool consumer_closed();

private:
    std::mutex m_;
    std::condition_variable cv_;
    std::deque<std::string> q_;
    bool closed_ = false, consumer_closed_ = false;
};

bool read_file(const fs::path &p, std::string &out);
bool write_file(const fs::path &p, const std::string &data);
std::string current_exe();
std::optional<std::string> getenv_str(const char *name);
void open_browser(const std::string &url);
std::string path_str(const fs::path &p);  // UTF-8 text of a path, as Rust's display()

} // namespace sys
