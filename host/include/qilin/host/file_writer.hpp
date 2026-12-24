#pragma once

#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <functional>
#include <mutex>
#include <string>
#include <thread>

namespace qilin::host {

// Files written during play (the settings changed by F3, F11 or the menu; F9's capture for a report) on a
// thread of their own. They were written on the thread that draws and presents, and each write ends with a
// sync to the disk (10-150 ms on a hard disk, more for a capture of megabytes): the picture stopped meanwhile.
//
// Jobs run one at a time, in the order posted. A job posted with a key replaces one of the same key that
// hasn't begun (in its place in the order): the newest settings are the ones written, once. A job reports
// its own failures (through a flag or a message the poster reads); an exception leaving one is dropped.
// With no thread to be had, a job runs on the poster's thread, as it did before there was one.
class FileWriter {
public:
    FileWriter() = default;
    FileWriter(const FileWriter&) = delete;
    FileWriter& operator=(const FileWriter&) = delete;
    ~FileWriter();  // runs what is left, then joins

    void post(std::function<void()> job, std::string key = {});
    // Returns once every job posted before the call has run (true), or when `limit` has passed first
    // (false). On the writer's own thread (a job waiting for itself) it returns false at once.
    bool wait();
    bool wait(std::chrono::milliseconds limit);
    bool busy() const;  // a job waiting or running

private:
    struct Job {
        std::string key;
        std::function<void()> run;
    };
    bool wait_until(const std::chrono::steady_clock::time_point* until);
    void loop();
    mutable std::mutex mutex_;
    std::condition_variable wake_, done_;
    std::deque<Job> jobs_;
    uint64_t posted_ = 0, finished_ = 0;  // (one count per job in the queue: a replaced one keeps its count)
    bool running_ = false, stop_ = false;
    std::thread thread_;
};

// The program's writer: made at its first use and never destroyed (the process ends with std::_Exit, and a
// thread waiting on a condition variable destroyed at exit can hang), so exit and the fatal paths wait for it
// explicitly (wait_for_file_writes).
FileWriter& file_writer();
// The program's writer waited for, at most `limit` (exit, a fatal stop); false if writes were left.
bool wait_for_file_writes(std::chrono::milliseconds limit = std::chrono::seconds(5));

}  // namespace qilin::host
