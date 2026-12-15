#include "sys.hpp"

#include <cstdlib>
#include <cstring>
#include <fstream>
#include <sstream>
#include <thread>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#else
#include <arpa/inet.h>
#include <fcntl.h>
#include <netdb.h>
#include <netinet/in.h>
#include <signal.h>
#include <spawn.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <sys/wait.h>
#include <unistd.h>
extern char **environ;
#endif

namespace sys {

double secs_since(Clock::time_point t) { return std::chrono::duration<double>(Clock::now() - t).count(); }

void sleep_s(double s) {
    if (s > 0) std::this_thread::sleep_for(std::chrono::duration<double>(s));
}

uint64_t now_unix() {
    return (uint64_t)std::chrono::duration_cast<std::chrono::seconds>(std::chrono::system_clock::now().time_since_epoch()).count();
}

std::optional<std::string> getenv_str(const char *name) {
    const char *v = std::getenv(name);
    if (!v) return std::nullopt;
    return std::string(v);
}

std::string path_str(const fs::path &p) { return p.u8string(); }

bool read_file(const fs::path &p, std::string &out) {
    std::ifstream f(p, std::ios::binary);
    if (!f) return false;
    std::ostringstream ss;
    ss << f.rdbuf();
    out = ss.str();
    return !f.bad();
}

bool write_file(const fs::path &p, const std::string &data) {
    std::ofstream f(p, std::ios::binary | std::ios::trunc);
    if (!f) return false;
    f.write(data.data(), (std::streamsize)data.size());
    return (bool)f;
}

bool LineReader::next(std::string &line) {
    while (true) {
        size_t nl = buf_.find('\n');
        if (nl != std::string::npos) {
            line = buf_.substr(0, nl);
            if (!line.empty() && line.back() == '\r') line.pop_back();
            buf_.erase(0, nl + 1);
            return true;
        }
        if (eof_ || !p_) {
            if (buf_.empty()) return false;
            line = std::move(buf_);
            buf_.clear();
            if (!line.empty() && line.back() == '\r') line.pop_back();
            return true;
        }
        char tmp[8192];
        size_t n = p_->read(tmp, sizeof tmp);
        if (n == 0) eof_ = true;
        else buf_.append(tmp, n);
    }
}

std::string LineReader::rest() {
    std::string out = std::move(buf_);
    buf_.clear();
    if (!p_) return out;
    char tmp[8192];
    size_t n;
    while ((n = p_->read(tmp, sizeof tmp)) > 0) out.append(tmp, n);
    eof_ = true;
    return out;
}

bool LineQueue::send(std::string line) {
    std::lock_guard<std::mutex> g(m_);
    if (consumer_closed_ || closed_) return false;
    q_.push_back(std::move(line));
    cv_.notify_one();
    return true;
}

bool LineQueue::recv(std::string &line) {
    std::unique_lock<std::mutex> g(m_);
    cv_.wait(g, [&] { return !q_.empty() || closed_; });
    if (q_.empty()) return false;
    line = std::move(q_.front());
    q_.pop_front();
    return true;
}

int LineQueue::recv_for(std::string &line, std::chrono::milliseconds timeout) {
    std::unique_lock<std::mutex> g(m_);
    if (!cv_.wait_for(g, timeout, [&] { return !q_.empty() || closed_; })) return 0;
    if (q_.empty()) return -1;
    line = std::move(q_.front());
    q_.pop_front();
    return 1;
}

std::optional<std::string> LineQueue::try_recv() {
    std::lock_guard<std::mutex> g(m_);
    if (q_.empty()) return std::nullopt;
    std::string s = std::move(q_.front());
    q_.pop_front();
    return s;
}

void LineQueue::close() {
    std::lock_guard<std::mutex> g(m_);
    closed_ = true;
    cv_.notify_all();
}

void LineQueue::close_consumer() {
    std::lock_guard<std::mutex> g(m_);
    consumer_closed_ = true;
    cv_.notify_all();
}

bool LineQueue::consumer_closed() {
    std::lock_guard<std::mutex> g(m_);
    return consumer_closed_;
}

RunResult run(const std::vector<std::string> &argv, const std::string &input, bool input_piped) {
    RunResult r;
    SpawnOptions o;
    o.in = input_piped ? Stdio::Piped : Stdio::Null;
    o.out = Stdio::Piped;
    o.err = Stdio::Piped;
    std::string error;
    auto c = Child::spawn(argv, o, &error);
    if (!c) {
        r.err = error;
        return r;
    }
    r.started = true;
    auto in = c->take_stdin();
    LineReader out(c->take_stdout()), err(c->take_stderr());
    std::thread te([&] { r.err = err.rest(); });
    if (in) {
        in->write_all(input);
        in->close();
    }
    r.out = out.rest();
    te.join();
    r.code = c->wait();
    return r;
}

#ifdef _WIN32

static std::wstring widen(const std::string &s) {
    if (s.empty()) return std::wstring();
    int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), (int)s.size(), nullptr, 0);
    std::wstring w((size_t)n, L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.data(), (int)s.size(), &w[0], n);
    return w;
}

static std::string narrow(const std::wstring &w) {
    if (w.empty()) return std::string();
    int n = WideCharToMultiByte(CP_UTF8, 0, w.data(), (int)w.size(), nullptr, 0, nullptr, nullptr);
    std::string s((size_t)n, '\0');
    WideCharToMultiByte(CP_UTF8, 0, w.data(), (int)w.size(), &s[0], n, nullptr, nullptr);
    return s;
}

Pipe::~Pipe() { close(); }

size_t Pipe::read(char *buf, size_t n) {
    if (h_ == 0) return 0;
    DWORD got = 0;
    if (!ReadFile((HANDLE)h_, buf, (DWORD)n, &got, nullptr)) return 0;
    return got;
}

bool Pipe::write_all(const std::string &s) {
    if (h_ == 0) return false;
    size_t off = 0;
    while (off < s.size()) {
        DWORD put = 0;
        if (!WriteFile((HANDLE)h_, s.data() + off, (DWORD)(s.size() - off), &put, nullptr)) return false;
        off += put;
    }
    return true;
}

void Pipe::close() {
    if (h_ != 0) {
        CloseHandle((HANDLE)h_);
        h_ = 0;
    }
}

// MSVC C runtime argument quoting (what Rust's Command does on Windows).
static void append_arg(std::wstring &cmd, const std::wstring &arg) {
    if (!cmd.empty()) cmd += L' ';
    if (!arg.empty() && arg.find_first_of(L" \t\n\v\"") == std::wstring::npos) {
        cmd += arg;
        return;
    }
    cmd += L'"';
    size_t backslashes = 0;
    for (wchar_t c : arg) {
        if (c == L'\\') {
            backslashes++;
        } else if (c == L'"') {
            cmd.append(backslashes * 2 + 1, L'\\');
            cmd += L'"';
            backslashes = 0;
        } else {
            cmd.append(backslashes, L'\\');
            backslashes = 0;
            cmd += c;
        }
    }
    cmd.append(backslashes * 2, L'\\');
    cmd += L'"';
}

static std::mutex spawn_lock;

std::unique_ptr<Child> Child::spawn(const std::vector<std::string> &argv, const SpawnOptions &o, std::string *error) {
    if (argv.empty()) {
        if (error) *error = "empty command";
        return nullptr;
    }
    std::wstring cmd;
    for (auto &a : argv) append_arg(cmd, widen(a));
    std::vector<wchar_t> env;
    if (!o.env_remove.empty()) {
        wchar_t *block = GetEnvironmentStringsW();
        for (wchar_t *p = block; *p; p += wcslen(p) + 1) {
            std::wstring entry(p);
            size_t eq = entry.find(L'=', 1);
            std::wstring name = entry.substr(0, eq);
            bool drop = false;
            for (auto &r : o.env_remove)
                if (_wcsicmp(name.c_str(), widen(r).c_str()) == 0) drop = true;
            if (!drop) env.insert(env.end(), entry.c_str(), entry.c_str() + entry.size() + 1);
        }
        FreeEnvironmentStringsW(block);
        env.push_back(L'\0');
        if (env.size() == 1) env.push_back(L'\0');
    }
    std::lock_guard<std::mutex> g(spawn_lock);
    SECURITY_ATTRIBUTES sa{sizeof sa, nullptr, TRUE};
    HANDLE child_end[3] = {nullptr, nullptr, nullptr};
    HANDLE parent_end[3] = {nullptr, nullptr, nullptr};
    bool owned[3] = {false, false, false};
    Stdio modes[3] = {o.in, o.out, o.err};
    DWORD std_ids[3] = {STD_INPUT_HANDLE, STD_OUTPUT_HANDLE, STD_ERROR_HANDLE};
    auto cleanup = [&] {
        for (int i = 0; i < 3; i++) {
            if (owned[i] && child_end[i]) CloseHandle(child_end[i]);
            if (parent_end[i]) CloseHandle(parent_end[i]);
        }
    };
    for (int i = 0; i < 3; i++) {
        if (modes[i] == Stdio::Piped) {
            HANDLE r, w;
            if (!CreatePipe(&r, &w, &sa, 0)) {
                cleanup();
                if (error) *error = "cannot create a pipe";
                return nullptr;
            }
            child_end[i] = i == 0 ? r : w;
            parent_end[i] = i == 0 ? w : r;
            SetHandleInformation(parent_end[i], HANDLE_FLAG_INHERIT, 0);
            owned[i] = true;
        } else if (modes[i] == Stdio::Null) {
            child_end[i] = CreateFileW(L"NUL", i == 0 ? GENERIC_READ : GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, &sa, OPEN_EXISTING, 0, nullptr);
            owned[i] = true;
        } else {
            // this process's own handle, duplicated as an inheritable copy for this child only
            HANDLE h = GetStdHandle(std_ids[i]), copy = nullptr;
            if (h && h != INVALID_HANDLE_VALUE &&
                DuplicateHandle(GetCurrentProcess(), h, GetCurrentProcess(), &copy, 0, TRUE, DUPLICATE_SAME_ACCESS)) {
                child_end[i] = copy;
                owned[i] = true;
            }
        }
    }
    // Only these handles go to the child, even while other threads spawn processes.
    std::vector<HANDLE> inherit;
    for (int i = 0; i < 3; i++) {
        HANDLE h = child_end[i];
        if (!h || h == INVALID_HANDLE_VALUE) continue;
        bool dup = false;
        for (HANDLE x : inherit) dup |= x == h;
        if (!dup) inherit.push_back(h);
    }
    SIZE_T attr_size = 0;
    InitializeProcThreadAttributeList(nullptr, 1, 0, &attr_size);
    std::vector<char> attr_buf(attr_size);
    auto attrs = (LPPROC_THREAD_ATTRIBUTE_LIST)attr_buf.data();
    bool have_attrs = InitializeProcThreadAttributeList(attrs, 1, 0, &attr_size) &&
                      (inherit.empty() || UpdateProcThreadAttribute(attrs, 0, PROC_THREAD_ATTRIBUTE_HANDLE_LIST, inherit.data(), inherit.size() * sizeof(HANDLE), nullptr, nullptr));
    STARTUPINFOEXW si;
    ZeroMemory(&si, sizeof si);
    si.StartupInfo.cb = sizeof si;
    si.StartupInfo.dwFlags = STARTF_USESTDHANDLES;
    si.StartupInfo.hStdInput = child_end[0];
    si.StartupInfo.hStdOutput = child_end[1];
    si.StartupInfo.hStdError = child_end[2];
    DWORD flags = CREATE_UNICODE_ENVIRONMENT;
    if (have_attrs && !inherit.empty()) {
        si.lpAttributeList = attrs;
        flags |= EXTENDED_STARTUPINFO_PRESENT;
    }
    PROCESS_INFORMATION pi;
    ZeroMemory(&pi, sizeof pi);
    std::vector<wchar_t> cmdline(cmd.begin(), cmd.end());
    cmdline.push_back(L'\0');
    BOOL ok = CreateProcessW(nullptr, cmdline.data(), nullptr, nullptr, TRUE, flags, env.empty() ? nullptr : env.data(), nullptr, &si.StartupInfo, &pi);
    DWORD last = GetLastError();
    if (have_attrs) DeleteProcThreadAttributeList(attrs);
    for (int i = 0; i < 3; i++)
        if (owned[i] && child_end[i]) CloseHandle(child_end[i]);
    if (!ok) {
        for (int i = 0; i < 3; i++)
            if (parent_end[i]) CloseHandle(parent_end[i]);
        if (error) {
            wchar_t *msg = nullptr;
            FormatMessageW(FORMAT_MESSAGE_ALLOCATE_BUFFER | FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS, nullptr, last, 0, (LPWSTR)&msg, 0, nullptr);
            std::string m = msg ? narrow(msg) : "error " + std::to_string(last);
            if (msg) LocalFree(msg);
            while (!m.empty() && (m.back() == '\n' || m.back() == '\r' || m.back() == ' ' || m.back() == '.')) m.pop_back();
            *error = m + " (os error " + std::to_string(last) + ")";
        }
        return nullptr;
    }
    CloseHandle(pi.hThread);
    std::unique_ptr<Child> c(new Child());
    c->proc_ = (intptr_t)pi.hProcess;
    if (parent_end[0]) c->in_.reset(new Pipe((intptr_t)parent_end[0]));
    if (parent_end[1]) c->out_.reset(new Pipe((intptr_t)parent_end[1]));
    if (parent_end[2]) c->err_.reset(new Pipe((intptr_t)parent_end[2]));
    return c;
}

Child::~Child() {
    if (proc_) CloseHandle((HANDLE)proc_);
}

std::optional<int> Child::try_wait() {
    if (code_) return code_;
    if (WaitForSingleObject((HANDLE)proc_, 0) != WAIT_OBJECT_0) return std::nullopt;
    DWORD code = 0;
    GetExitCodeProcess((HANDLE)proc_, &code);
    code_ = (int)code;
    return code_;
}

int Child::wait() {
    if (code_) return *code_;
    WaitForSingleObject((HANDLE)proc_, INFINITE);
    DWORD code = 0;
    GetExitCodeProcess((HANDLE)proc_, &code);
    code_ = (int)code;
    return *code_;
}

void Child::kill() {
    if (!code_) TerminateProcess((HANDLE)proc_, 1);
}

std::string current_exe() {
    wchar_t buf[32768];
    DWORD n = GetModuleFileNameW(nullptr, buf, 32768);
    return narrow(std::wstring(buf, n));
}

void open_browser(const std::string &url) {
    SpawnOptions o;
    o.in = o.out = o.err = Stdio::Null;
    std::string error;
    Child::spawn({"cmd", "/c", "start", "", url}, o, &error);
}

struct WinsockInit {
    WinsockInit() {
        WSADATA d;
        WSAStartup(MAKEWORD(2, 2), &d);
    }
};
static void winsock() { static WinsockInit init; }

Socket::~Socket() { closesocket((SOCKET)s_); }

void Socket::set_timeouts(int read_s, int write_s) {
    DWORD r = (DWORD)read_s * 1000, w = (DWORD)write_s * 1000;
    setsockopt((SOCKET)s_, SOL_SOCKET, SO_RCVTIMEO, (const char *)&r, sizeof r);
    setsockopt((SOCKET)s_, SOL_SOCKET, SO_SNDTIMEO, (const char *)&w, sizeof w);
}

long Socket::read(char *buf, size_t n) {
    int got = recv((SOCKET)s_, buf, (int)n, 0);
    return got < 0 ? -1 : got;
}

bool Socket::write_all(const std::string &s) {
    size_t off = 0;
    while (off < s.size()) {
        int put = send((SOCKET)s_, s.data() + off, (int)(s.size() - off), 0);
        if (put <= 0) return false;
        off += (size_t)put;
    }
    return true;
}

Listener::~Listener() {
    if (s_ != -1) closesocket((SOCKET)s_);
}

std::unique_ptr<Socket> Listener::accept() {
    SOCKET c = ::accept((SOCKET)s_, nullptr, nullptr);
    if (c == INVALID_SOCKET) return nullptr;
    return std::unique_ptr<Socket>(new Socket((intptr_t)c));
}

#define MG_INVALID_SOCKET ((intptr_t)INVALID_SOCKET)
#define MG_CLOSE_SOCKET(s) closesocket((SOCKET)(s))

#else  // POSIX

Pipe::~Pipe() { close(); }

size_t Pipe::read(char *buf, size_t n) {
    if (h_ < 0) return 0;
    while (true) {
        ssize_t got = ::read((int)h_, buf, n);
        if (got < 0 && errno == EINTR) continue;
        return got < 0 ? 0 : (size_t)got;
    }
}

bool Pipe::write_all(const std::string &s) {
    if (h_ < 0) return false;
    size_t off = 0;
    while (off < s.size()) {
        ssize_t put = ::write((int)h_, s.data() + off, s.size() - off);
        if (put < 0 && errno == EINTR) continue;
        if (put <= 0) return false;
        off += (size_t)put;
    }
    return true;
}

void Pipe::close() {
    if (h_ >= 0) {
        ::close((int)h_);
        h_ = -1;
    }
}

std::unique_ptr<Child> Child::spawn(const std::vector<std::string> &argv, const SpawnOptions &o, std::string *error) {
    if (argv.empty()) {
        if (error) *error = "empty command";
        return nullptr;
    }
    static bool sigpipe_ignored = (signal(SIGPIPE, SIG_IGN), true);
    (void)sigpipe_ignored;
    posix_spawn_file_actions_t fa;
    posix_spawn_file_actions_init(&fa);
    int parent_end[3] = {-1, -1, -1}, child_end[3] = {-1, -1, -1};
    Stdio modes[3] = {o.in, o.out, o.err};
    for (int i = 0; i < 3; i++) {
        if (modes[i] == Stdio::Piped) {
            int fds[2];
            if (pipe(fds) != 0) {
                if (error) *error = "cannot create a pipe";
                posix_spawn_file_actions_destroy(&fa);
                return nullptr;
            }
            fcntl(fds[0], F_SETFD, FD_CLOEXEC);
            fcntl(fds[1], F_SETFD, FD_CLOEXEC);
            child_end[i] = i == 0 ? fds[0] : fds[1];
            parent_end[i] = i == 0 ? fds[1] : fds[0];
            posix_spawn_file_actions_adddup2(&fa, child_end[i], i);
        } else if (modes[i] == Stdio::Null) {
            posix_spawn_file_actions_addopen(&fa, i, "/dev/null", i == 0 ? O_RDONLY : O_WRONLY, 0);
        }
    }
    std::vector<char *> args;
    for (auto &a : argv) args.push_back(const_cast<char *>(a.c_str()));
    args.push_back(nullptr);
    std::vector<char *> envp;
    for (char **e = environ; *e; e++) {
        bool drop = false;
        for (auto &r : o.env_remove)
            if (std::strncmp(*e, r.c_str(), r.size()) == 0 && (*e)[r.size()] == '=') drop = true;
        if (!drop) envp.push_back(*e);
    }
    envp.push_back(nullptr);
    pid_t pid;
    int rc = posix_spawnp(&pid, args[0], &fa, nullptr, args.data(), envp.data());
    posix_spawn_file_actions_destroy(&fa);
    for (int i = 0; i < 3; i++)
        if (child_end[i] >= 0) ::close(child_end[i]);
    if (rc != 0) {
        for (int i = 0; i < 3; i++)
            if (parent_end[i] >= 0) ::close(parent_end[i]);
        if (error) *error = std::string(strerror(rc)) + " (os error " + std::to_string(rc) + ")";
        return nullptr;
    }
    std::unique_ptr<Child> c(new Child());
    c->proc_ = pid;
    if (parent_end[0] >= 0) c->in_.reset(new Pipe(parent_end[0]));
    if (parent_end[1] >= 0) c->out_.reset(new Pipe(parent_end[1]));
    if (parent_end[2] >= 0) c->err_.reset(new Pipe(parent_end[2]));
    return c;
}

Child::~Child() {}

static int decode_status(int st) { return WIFEXITED(st) ? WEXITSTATUS(st) : 128 + (WIFSIGNALED(st) ? WTERMSIG(st) : 0); }

std::optional<int> Child::try_wait() {
    if (code_) return code_;
    int st;
    pid_t r = waitpid((pid_t)proc_, &st, WNOHANG);
    if (r == (pid_t)proc_) code_ = decode_status(st);
    return code_;
}

int Child::wait() {
    if (code_) return *code_;
    int st;
    while (waitpid((pid_t)proc_, &st, 0) < 0 && errno == EINTR) {}
    code_ = decode_status(st);
    return *code_;
}

void Child::kill() {
    if (!code_) ::kill((pid_t)proc_, SIGKILL);
}

std::string current_exe() {
    char buf[4096];
    ssize_t n = readlink("/proc/self/exe", buf, sizeof buf - 1);
    if (n > 0) return std::string(buf, (size_t)n);
    return "mango-host";
}

void open_browser(const std::string &url) {
    SpawnOptions o;
    o.in = o.out = o.err = Stdio::Null;
    std::string error;
#ifdef __APPLE__
    Child::spawn({"open", url}, o, &error);
#else
    Child::spawn({"xdg-open", url}, o, &error);
#endif
}

static void winsock() {}

Socket::~Socket() { ::close((int)s_); }

void Socket::set_timeouts(int read_s, int write_s) {
    timeval r{read_s, 0}, w{write_s, 0};
    setsockopt((int)s_, SOL_SOCKET, SO_RCVTIMEO, &r, sizeof r);
    setsockopt((int)s_, SOL_SOCKET, SO_SNDTIMEO, &w, sizeof w);
}

long Socket::read(char *buf, size_t n) {
    ssize_t got = recv((int)s_, buf, n, 0);
    return got < 0 ? -1 : (long)got;
}

bool Socket::write_all(const std::string &s) {
    size_t off = 0;
    while (off < s.size()) {
        ssize_t put = send((int)s_, s.data() + off, s.size() - off, MSG_NOSIGNAL);
        if (put <= 0) return false;
        off += (size_t)put;
    }
    return true;
}

Listener::~Listener() {
    if (s_ != -1) ::close((int)s_);
}

std::unique_ptr<Socket> Listener::accept() {
    int c = ::accept((int)s_, nullptr, nullptr);
    if (c < 0) return nullptr;
    return std::unique_ptr<Socket>(new Socket(c));
}

#define MG_INVALID_SOCKET ((intptr_t)-1)
#define MG_CLOSE_SOCKET(s) ::close((int)(s))

#endif

std::unique_ptr<Listener> Listener::bind(const std::string &addr, std::string *error) {
    winsock();
    size_t colon = addr.rfind(':');
    if (colon == std::string::npos) {
        if (error) *error = "expected host:port";
        return nullptr;
    }
    std::string host = addr.substr(0, colon);
    if (host.size() >= 2 && host.front() == '[' && host.back() == ']') host = host.substr(1, host.size() - 2);
    char *end = nullptr;
    unsigned long port = std::strtoul(addr.c_str() + colon + 1, &end, 10);
    if (!end || *end || port > 65535) {
        if (error) *error = "bad port";
        return nullptr;
    }
    std::string last = "cannot bind";
    for (unsigned long p = port; p < port + 50 && p <= 65535; p++) {
        addrinfo hints{}, *res = nullptr;
        hints.ai_socktype = SOCK_STREAM;
        hints.ai_flags = AI_PASSIVE;
        if (getaddrinfo(host.c_str(), std::to_string(p).c_str(), &hints, &res) != 0 || !res) {
            last = "cannot resolve " + host;
            continue;
        }
        intptr_t s = (intptr_t)socket(res->ai_family, res->ai_socktype, res->ai_protocol);
        if (s == MG_INVALID_SOCKET) {
            freeaddrinfo(res);
            continue;
        }
#ifndef _WIN32
        int one = 1;
        setsockopt((int)s, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one);
#endif
        if (::bind(s, res->ai_addr, (int)res->ai_addrlen) == 0 && listen(s, 128) == 0) {
            char hostbuf[INET6_ADDRSTRLEN] = "";
            sockaddr_storage ss{};
            socklen_t len = sizeof ss;
            getsockname(s, (sockaddr *)&ss, &len);
            std::string text;
            if (ss.ss_family == AF_INET6) {
                inet_ntop(AF_INET6, &((sockaddr_in6 *)&ss)->sin6_addr, hostbuf, sizeof hostbuf);
                text = "[" + std::string(hostbuf) + "]:" + std::to_string(ntohs(((sockaddr_in6 *)&ss)->sin6_port));
            } else {
                inet_ntop(AF_INET, &((sockaddr_in *)&ss)->sin_addr, hostbuf, sizeof hostbuf);
                text = std::string(hostbuf) + ":" + std::to_string(ntohs(((sockaddr_in *)&ss)->sin_port));
            }
            freeaddrinfo(res);
            std::unique_ptr<Listener> l(new Listener());
            l->s_ = s;
            l->addr_ = text;
            return l;
        }
#ifdef _WIN32
        last = "bind failed (os error " + std::to_string(WSAGetLastError()) + ")";
#else
        last = std::string("bind failed: ") + strerror(errno);
#endif
        MG_CLOSE_SOCKET(s);
        freeaddrinfo(res);
    }
    if (error) *error = last;
    return nullptr;
}

std::unique_ptr<Socket> Socket::connect(const std::string &addr, std::string *error) {
    winsock();
    size_t colon = addr.rfind(':');
    if (colon == std::string::npos) {
        if (error) *error = "expected host:port";
        return nullptr;
    }
    std::string host = addr.substr(0, colon), port = addr.substr(colon + 1);
    if (host.size() >= 2 && host.front() == '[' && host.back() == ']') host = host.substr(1, host.size() - 2);
    addrinfo hints{}, *res = nullptr;
    hints.ai_socktype = SOCK_STREAM;
    if (getaddrinfo(host.c_str(), port.c_str(), &hints, &res) != 0 || !res) {
        if (error) *error = "cannot resolve " + host;
        return nullptr;
    }
    std::string last = "cannot connect to " + addr;
    for (addrinfo *r = res; r; r = r->ai_next) {
        intptr_t s = (intptr_t)socket(r->ai_family, r->ai_socktype, r->ai_protocol);
        if (s == MG_INVALID_SOCKET) continue;
        if (::connect(s, r->ai_addr, (int)r->ai_addrlen) == 0) {
            freeaddrinfo(res);
            return std::unique_ptr<Socket>(new Socket(s));
        }
        MG_CLOSE_SOCKET(s);
    }
    freeaddrinfo(res);
    if (error) *error = last;
    return nullptr;
}

} // namespace sys
