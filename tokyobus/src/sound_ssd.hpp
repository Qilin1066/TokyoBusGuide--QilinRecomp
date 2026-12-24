// Tokyo Bus Guide (tbg1)'s own IOP sound driver, SSD.IRX ("SSD: Starting ssd module...", built Mar 26 2001), natively.
//
// The module sits on libsd and registers one SIF RPC server, id 0x00022348; the command is the RPC function
// number. It keeps sound effect banks (.VAC) in sound memory, plays their entries on voices, fades voice volumes on
// a 240 Hz timer, streams BGM (.INF: 16-bit PCM in 512-byte left/right blocks) into a core's sound data input,
// and streams .VAG files through a voice (voice guidance, jingles). docs/sound.md has the full command table, the
// buffer layouts and what was learnt from the module's code.
#pragma once

#include <cstdint>
#include <map>
#include <memory>
#include <vector>

#include "sound_system.hpp"

namespace tokyobus::sound {

inline constexpr uint32_t kSsdRpcId = 0x00022348;

class SsdServer {
public:
    explicit SsdServer(SoundSystem& system);
    ~SsdServer();
    // Registers the RPC server with `system`.
    void start();
    void call(uint32_t fn, std::span<const uint8_t> send, std::span<uint8_t> receive);

    // For tests.
    struct VacEntry {
        uint32_t size = 0, pitch = 0, address = 0;
    };
    struct Vac {
        uint32_t base = 0;
        std::vector<VacEntry> entries;
    };
    const Vac* vac(uint32_t handle) const;
    int bstream_state(uint32_t handle) const;
    int vstream_state(uint32_t handle) const;
    void wait_idle();  // until the stream worker has done what was posted

private:
    struct Fade;
    struct Bstream;
    struct Vstream;

    uint32_t spu_alloc(uint32_t bytes);
    uint32_t spu_try_alloc(uint32_t bytes);  // 0: no room
    void spu_free(uint32_t address);
    void set_voice_volume(unsigned core, unsigned voice, uint16_t l, uint16_t r);
    void timer_tick();
    void feed(size_t frames);
    // Command 0x300: the bank's handle (0: no such file) into `receive`, once it is read and in sound memory.
    void load_vac(const std::string& name, uint32_t lba, uint32_t size, std::span<uint8_t> receive);
    bool open_file(const std::string& name, uint32_t lba_in, uint32_t size_in, uint32_t& lba, uint32_t& size);

    uint32_t bstream_open(unsigned core, bool autoplay, const std::string& name, uint32_t lba, uint32_t size);
    void bstream_play(Bstream& b);
    void bstream_stop(Bstream& b);
    void bstream_fill(std::shared_ptr<Bstream> b);

    uint32_t vstream_open(unsigned core, unsigned voice, bool autoplay, const std::string& name, uint32_t lba, uint32_t size);
    void vstream_play(Vstream& v);
    void vstream_stop(Vstream& v);
    void vstream_refill(Vstream& v, unsigned half);
    void vstream_tick(Vstream& v);

    SoundSystem& sys_;
    uint16_t stereo_ = 1;  // command 1; 0: mono (voice volumes as the louder side, BGM's channels averaged)
    std::map<uint32_t, Vac> vacs_;
    std::vector<std::unique_ptr<Fade>> fades_;
    std::map<uint32_t, std::shared_ptr<Bstream>> bstreams_;
    std::map<uint32_t, std::shared_ptr<Vstream>> vstreams_;
    struct Block {
        uint32_t address, size;
        bool used;
    };
    std::vector<Block> spu_heap_;
    uint32_t next_handle_ = 0x00080000;
};

}  // namespace tokyobus::sound
