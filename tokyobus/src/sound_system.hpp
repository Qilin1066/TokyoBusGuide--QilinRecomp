// The sound side of the machine: the SPU2, the native IOP sound modules that drive it, their timers, the disc
// reads their streams make, and the RPC servers they register (docs/sound.md).
//
// Threads: the guest's RPC calls (the EE's thread) and the mixer (sound_output.cpp, or a test calling render) both
// go through SoundSystem under one lock; disc reads for streams run on a worker thread of their own, so the mixer
// never waits on the disc.
#pragma once

#include <condition_variable>
#include <cstdint>
#include <deque>
#include <functional>
#include <memory>
#include <mutex>
#include <span>
#include <string>
#include <thread>
#include <vector>

#include "spu2.hpp"

namespace tokyobus::sound {

// What the sound modules need of the disc (part G's cdvd provides it; tests give a fake). Paths are as the IOP
// modules ask for them ("\SOUND\BGM\BGM03.INF", "cdrom0:\SOUND\SYSTEMSE.VAC;1": the device and ";1" are dropped).
class SoundDisc {
public:
    virtual ~SoundDisc() = default;
    // The file's LBA and size, or false if there is none by that name.
    virtual bool find(const std::string& path, uint32_t& lba, uint32_t& size) = 0;
    // `bytes.size()` bytes from byte `offset` of the extent starting at `lba`. False on a read error.
    virtual bool read(uint32_t lba, uint64_t offset, std::span<uint8_t> bytes) = 0;
};

// What the sound modules need of the IOP beyond their RPC calls: SIF DMA to the EE (status blocks the IOP modules
// send on their own), IOP memory (buffers the EE sends commands into by SIF DMA), and the IOP heap. sound_iop.cpp
// implements it over part G's tokyobus::iop::Iop; tests give a fake. Called from the guest's thread (inside an RPC
// call) and from the mixer's (a module's timer), so an implementation must allow both (docs/sound.md, "Interfaces").
class SoundIop {
public:
    virtual ~SoundIop() = default;
    virtual void ee_write(uint32_t ee_address, std::span<const uint8_t> bytes) = 0;
    virtual void iop_read(uint32_t iop_address, std::span<uint8_t> bytes) = 0;
    virtual void iop_write(uint32_t iop_address, std::span<const uint8_t> bytes) = 0;
    virtual uint32_t iop_alloc(uint32_t bytes) = 0;  // 0 when full
    virtual void iop_free(uint32_t address) = 0;
    // Inside an RPC call (the guest's thread): `size` bytes `read` fills from the disc, written to EE memory at
    // `ee_address` with the call's answer. Part G's IOP reads them on its host thread while the guest runs on, and the
    // call's later ee_writes go with the answer after them (a status saying the read is done never lands first); false
    // from `read` stops the program with `failure`. This default reads at once and writes as ee_write does.
    virtual void ee_write_read(uint32_t ee_address, uint32_t size, std::function<bool(std::span<uint8_t>)> read,
                               const std::string& failure);
    // Inside an RPC call (the guest's thread), whose receive buffer is `receive`: `work` (a bank read off the disc into
    // sound memory; it takes the lock itself, never the IOP's) on part G's host thread while the guest runs on, then
    // `after` on the guest's thread as the answer is delivered, with the answer's receive buffer and work's result.
    // One per call. This default does both at once, into `receive`.
    virtual void host_then(std::span<uint8_t> receive, std::function<bool()> work,
                           std::function<void(std::span<uint8_t> answer, bool ok)> after);
};

// A native SIF RPC server as part G's IOP registry (iop.hpp: IopServer) takes it: the id the EE binds to, and the
// call: function number, the EE's send buffer, the receive buffer to fill (its size is what the EE asked back).
struct SoundRpcServer {
    uint32_t id = 0;
    const char* name = "";
    std::function<void(uint32_t fn, std::span<const uint8_t> send, std::span<uint8_t> receive)> call;
};

class SoundSystem {
public:
    explicit SoundSystem(SoundDisc& disc);
    ~SoundSystem();
    SoundSystem(const SoundSystem&) = delete;
    SoundSystem& operator=(const SoundSystem&) = delete;

    SoundDisc& disc() { return disc_; }
    // The IOP side (fatal if none was given: a module that needs it was started without it).
    void set_iop(SoundIop* iop) { iop_ = iop; }
    bool has_iop() const { return iop_ != nullptr; }
    SoundIop& iop();
    // sceSdSetEffectAttr through the presets of the disc's own LIBSD.IRX, read the first time a mode other than 0
    // is asked for (lock held).
    void set_effect(unsigned core, unsigned mode, int16_t depth_l, int16_t depth_r, unsigned delay, unsigned feedback);
    Spu2& spu() { return spu_; }               // with lock() held
    std::mutex& lock() { return mutex_; }

    // A module's timer: `fn` runs (lock held) every `period_samples` (> 0) 48 kHz samples of the mixer's time.
    // Call with lock() held: the mixer's thread walks the timers while it renders.
    void add_timer(uint32_t period_samples, std::function<void()> fn);
    // Something to run before each mixed block (lock held), e.g. moving streamed PCM into the SPU2's input. Call
    // with lock() held, as add_timer.
    void add_feeder(std::function<void(size_t frames)> fn);
    // Disc work for the stream worker (runs without the lock; it takes it itself to hand data over). False when the
    // worker has stopped: the job was dropped and will never run.
    bool post(std::function<void()> job);
    // Runs what was posted, then ends the worker (posts after it are dropped): call it before the modules whose jobs
    // those are go away, as a job runs on its module (sound_iop.cpp). The destructor only ends the worker after the
    // job it is running, dropping the rest.
    void stop_worker();

    // Mix `frames` stereo frames (takes the lock).
    void render(int16_t* left_right, size_t frames);

    // The RPC servers the loaded modules registered.
    void register_server(SoundRpcServer server) { servers_.push_back(std::move(server)); }
    const std::vector<SoundRpcServer>& servers() const { return servers_; }
    // Convenience for tests and for the registry: call the server with that id (fatal if none).
    void call(uint32_t id, uint32_t fn, std::span<const uint8_t> send, std::span<uint8_t> receive);

private:
    struct Timer {
        uint32_t period = 0, left = 0;
        std::function<void()> fn;
    };
    void worker_main();
    void end_worker(bool drain);

    SoundDisc& disc_;
    SoundIop* iop_ = nullptr;
    std::mutex mutex_;
    Spu2 spu_;
    std::vector<Timer> timers_;
    std::vector<std::function<void(size_t)>> feeders_;
    std::vector<SoundRpcServer> servers_;

    std::mutex jobs_mutex_;
    std::condition_variable jobs_cv_;
    std::deque<std::function<void()>> jobs_;
    bool stopping_ = false, drain_ = false;
    std::thread worker_;
};

// Little-endian access to RPC buffers.
inline uint32_t rd32(std::span<const uint8_t> b, size_t off) {
    return off + 4 <= b.size() ? uint32_t(b[off]) | uint32_t(b[off + 1]) << 8 | uint32_t(b[off + 2]) << 16 | uint32_t(b[off + 3]) << 24 : 0;
}
inline uint16_t rd16(std::span<const uint8_t> b, size_t off) {
    return off + 2 <= b.size() ? static_cast<uint16_t>(b[off] | b[off + 1] << 8) : 0;
}
inline void wr32(std::span<uint8_t> b, size_t off, uint32_t v) {
    if (off + 4 > b.size()) return;
    for (int i = 0; i < 4; ++i) b[off + i] = static_cast<uint8_t>(v >> (8 * i));
}
inline void wr16(std::span<uint8_t> b, size_t off, uint16_t v) {
    if (off + 2 > b.size()) return;
    b[off] = static_cast<uint8_t>(v), b[off + 1] = static_cast<uint8_t>(v >> 8);
}
std::string rd_string(std::span<const uint8_t> b, size_t off);
// "cdrom0:\SOUND\X.VAC;1" -> "\SOUND\X.VAC"
std::string disc_path(const std::string& guest_path);

}  // namespace tokyobus::sound
