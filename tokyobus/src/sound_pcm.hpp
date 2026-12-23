// tbg2's LIBPCM.IRX ("PCM Stream driver"), natively: SIF RPC server 0x00030002 (fn & ~0xf the command, u32 words
// of arguments, the result in word 0 of the answer), streams of VAG ADPCM ("PCM " files) played through SPU2 voices
// (docs/sound.md, "tbg2: LIBPCM").
//
// A stream file: a 0x800-byte header ('PCM ', rate +0x0c, channels +0x10, loop +0x14, blocks +0x18, last block's
// bytes +0x1c, loop start block +0x20, loop end block +0x28), then blocks of channels x 0x800 bytes of ADPCM, one
// 0x800-byte run per channel. Each channel plays on a voice of its own (the module's: from init's first voice, two
// per stream) looping over a 4 x 0x800-byte ring in sound memory; a 60 Hz tick (the module's VBlank thread) refills
// the parts of the ring the voice has left, rewriting the loop flags, and writes each stream's 64-byte status to the
// EE (+0x10 handle, +0x14 state, +0x16 rate, +0x18 position, +0x1c total bytes). The disc is read ahead by the
// sound system's worker.
//
// Voices start as the module starts them: PITCH = rate*4096/48000, ADSR1 0x170f, ADSR2 0x1fc6. The volume law is
// the module's (0x4e40, docs/sound.md): 0x10000 = full = 0x3fff, the level applied twice for separate channels, a
// signed pan. Unverified: the handle's form ((sequence << 4) | slot, as LIBSTM's), fades counted in 60 Hz ticks, and
// init's descriptor table (allocated, left zero).
#pragma once

#include <array>
#include <cstdint>
#include <deque>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

#include "sound_system.hpp"

namespace tokyobus::sound {

inline constexpr uint32_t kLibPcmRpcId = 0x00030002;

class PcmServer {
public:
    explicit PcmServer(SoundSystem& system) : sys_(system) {}
    ~PcmServer();
    void start();  // registers the RPC server and the 60 Hz tick
    void call(uint32_t fn, std::span<const uint8_t> send, std::span<uint8_t> receive);

    // For LIBSND2's PCM entries (lock held): a stream from memory, played at once with a volume (0..0x10000) and pan.
    int32_t open_memory(std::shared_ptr<const std::vector<uint8_t>> image, uint32_t volume, uint32_t pan);
    int32_t play(uint32_t handle, uint32_t fade);
    int32_t stop(uint32_t handle);
    int32_t close(uint32_t handle);
    int32_t set_volume(uint32_t handle, uint32_t volume, uint32_t ticks);
    int state(uint32_t handle) const;  // 0 idle, 1 open, 2 preloaded, 3 paused, 4 playing; -1 no such handle
    bool initialised() const { return init_; }
    void wait_idle();  // tests: until the worker has read what was asked

private:
    struct Stream;
    Stream* find(uint32_t handle);
    const Stream* find(uint32_t handle) const;
    int32_t open(std::string name, uint32_t lba, uint32_t size, uint32_t offset, bool paused, std::shared_ptr<const std::vector<uint8_t>> mem);
    void tick();
    void refill(Stream& s, unsigned segment);
    void request(std::shared_ptr<Stream> s);
    static void read_ahead(SoundDisc& disc, std::shared_ptr<Stream> s);
    void start_voices(Stream& s);
    static void rewind(Stream& s);
    void apply_volume(Stream& s);
    static int32_t pan_gain(int32_t pan, bool right);
    void write_status(Stream& s);

    SoundSystem& sys_;
    bool init_ = false;
    uint32_t status_ee_ = 0, spu_base_ = 0, table_ = 0;
    unsigned core_ = 0, first_voice_ = 0, voices_ = 0, max_streams_ = 0;
    bool stereo_ = true;  // fn 0xd0's output mode (the module starts in stereo)
    std::vector<std::shared_ptr<Stream>> streams_;
    uint32_t sequence_ = 1;
};

}  // namespace tokyobus::sound
