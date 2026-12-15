// Session recording and replay, and the in-memory record store.
//
// A session is a directory:
//   meta.json       who/what/when (target, arguments, git commit, memgov hello)
//   stream.ndjson   every record, byte-for-byte as received, plus the studio's own records
//   system.csv      one row per sample: exact integers (bytes, ns)
//   processes.csv   one row per process per sample: exact integers
//   summary.json    written when the session ends
//
// The store keeps every record as the exact NDJSON line received from memgov (or written by the
// studio), so what the browser sees and what is recorded are byte-for-byte the same data.
#pragma once
#include <deque>
#include <fstream>
#include <optional>
#include <string>
#include <vector>

#include "json.hpp"
#include "sys.hpp"

namespace mg {

// UTC "YYYYMMDD-HHMMSS" (civil-from-days).
std::string utc_stamp(uint64_t unix_s);

class Recorder {
public:
    sys::fs::path dir;
    static std::unique_ptr<Recorder> create(const sys::fs::path &base, const std::string &name, const Value &meta, std::string *error);
    bool write(const std::string &line, const Value &v);
    bool finish(const Value &extra);

private:
    std::ofstream stream_, system_, processes_;
    uint64_t records_ = 0, samples_ = 0, decisions_ = 0, first_t_ns_ = 0, last_t_ns_ = 0;
};

// Reads the recorded stream of a session directory (or a stream.ndjson file directly).
bool read_stream(const std::string &path, std::vector<std::string> &lines, std::string *error);

struct StoreStatus {
    std::string mode;
    bool connected = false;
    std::string target;
    std::optional<std::string> recording;
    bool optimizer = false;
    bool dry_run = false;
    std::optional<std::string> last_error;
    bool replay_done = false;
};

class Store {
public:
    std::deque<Value> samples;
    std::optional<Value> start_event, hello;
    StoreStatus status;

    explicit Store(StoreStatus s) : status(std::move(s)) {}
    void push(const std::string &line, const Value &v);
    // Records with index >= after (at most limit), and the index to ask for next.
    std::vector<std::string> after(size_t after, size_t limit, size_t &next) const;
    size_t len() const { return base_ + records_.size(); }
    uint64_t latest_t_ns() const;
    std::vector<const Value *> sample_ptrs() const;

private:
    std::deque<std::string> records_;
    size_t base_ = 0;
};

} // namespace mg
