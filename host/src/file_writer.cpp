#include "qilin/host/file_writer.hpp"
#include "qilin/host/writes_under_way.hpp"

#include <system_error>
#include <utility>

namespace qilin::host {

void FileWriter::post(std::function<void()> job, std::string key) {
    if (!job) return;
    {
        std::unique_lock hold(mutex_);
        if (!key.empty()) {
            for (Job& waiting : jobs_) {
                if (waiting.key != key) continue;
                waiting.run.swap(job);
                hold.unlock();
                job = nullptr;  // (the replaced one let go of off the lock)
                return;
            }
        }
        if (!thread_.joinable() && !stop_) {
            try {
                thread_ = std::thread([this] { loop(); });
            } catch (const std::system_error&) {
                thread_ = std::thread();
            }
        }
        if (thread_.joinable()) {
            jobs_.push_back(Job{std::move(key), std::move(job)});
            write_posted();
            ++posted_;
            hold.unlock();
            wake_.notify_one();
            return;
        }
    }
    write_posted();
    const WriteRunning running;
    try {  // no thread to be had: here, as before
        job();
    } catch (...) {
    }
}

void FileWriter::loop() {
    std::unique_lock hold(mutex_);
    for (;;) {
        wake_.wait(hold, [this] { return !jobs_.empty() || stop_; });
        if (jobs_.empty()) return;  // stopping, with nothing left to run
        std::function<void()> job = std::move(jobs_.front().run);
        jobs_.pop_front();
        running_ = true;
        hold.unlock();
        {
            const WriteRunning running;
            try {
                job();
            } catch (...) {
            }
        }
        job = nullptr;
        hold.lock();
        running_ = false;
        ++finished_;
        done_.notify_all();
    }
}

bool FileWriter::wait_until(const std::chrono::steady_clock::time_point* until) {
    std::unique_lock hold(mutex_);
    if (thread_.joinable() && std::this_thread::get_id() == thread_.get_id()) return false;
    const uint64_t target = posted_;
    const auto reached = [&] { return finished_ >= target; };
    if (!until) {
        done_.wait(hold, reached);
        return true;
    }
    return done_.wait_until(hold, *until, reached);
}

bool FileWriter::wait() { return wait_until(nullptr); }

bool FileWriter::wait(std::chrono::milliseconds limit) {
    const auto until = std::chrono::steady_clock::now() + limit;
    return wait_until(&until);
}

bool FileWriter::busy() const {
    const std::lock_guard hold(mutex_);
    return running_ || !jobs_.empty();
}

FileWriter::~FileWriter() {
    {
        const std::lock_guard hold(mutex_);
        stop_ = true;
    }
    wake_.notify_one();
    if (thread_.joinable() && std::this_thread::get_id() != thread_.get_id()) thread_.join();
    else if (thread_.joinable()) thread_.detach();
}

FileWriter& file_writer() {
    static FileWriter* const writer = new FileWriter;  // never destroyed: see the header
    return *writer;
}

bool wait_for_file_writes(std::chrono::milliseconds limit) { return file_writer().wait(limit); }

}  // namespace qilin::host
