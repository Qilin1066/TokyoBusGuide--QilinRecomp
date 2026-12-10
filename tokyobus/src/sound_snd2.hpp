// tbg2's LIBSND2.IRX ("Sound driver2", an EzMIDI-style driver over MODHSYN/MODMIDI/MODSESQ/SDHD/LIBPCM), natively
// (docs/sound.md, "tbg2: LIBSND2").
//
// One RPC call, fn 0x9010 (init, a 0x100-byte struct), answers the IOP address of a 0x400-byte command buffer. From
// then on the EE sends packed command words into it by SIF DMA (word 0 a serial, the word count at +0x3ec) once the
// status block's serial (+0x104) says the last buffer was taken. A 240 Hz tick (the module's 4167 us hard timer)
// takes the buffer, runs the commands, plays the sequences and fades, and sends the 0x140-byte status block to the
// EE when it changed:
//   +0x000 48 x {s16 handle, s8 state (1 playing), u8 0}   +0x0c0 16 x {s16 port fader, s16 0}
//   +0x100 load state (toggle << 1 | busy)   +0x104 serial taken   +0x108 last load's result (< 0: error)
// Banks are chunked files on the disc (by LSN, from SOUND.FPD): 16-byte headers {tag, u32 bytes, 2 words} then the
// bytes: "SAF " (a 16-byte head, then 12-byte SE entries: u8 type, u8 program/sequence/stream, u8 note, u8 ?, u8
// volume, u8 group, ...), "HD  "/"BD  " (synth_hd.hpp), "SQ  " (synth_sq.hpp), "STRM" (+4 count, 64-byte entries
// from +0x10, word 0 an offset in the chunk), "END ". An SE entry of type 4 plays an HD program's note, 0 an SQ
// sequence on the bank's programs, 5 a PCM stream (LIBPCM).
//
// The command words' bit fields are exact (from the module's code). The semantics marked "unverified" in
// docs/sound.md (SE entry bytes beyond type/program/note/volume/group, pitch command mode 0's unit, the effect
// command's 1-based mode, the output mode values, the init struct's effect words) could not be checked against a
// real bank: tbg2's SOUND.FPD is beyond the end of the truncated image at hand.
#pragma once

#include <array>
#include <atomic>
#include <cstdint>
#include <map>
#include <memory>
#include <optional>
#include <vector>

#include "sound_system.hpp"
#include "synth_hd.hpp"
#include "synth_sq.hpp"

namespace tokyobus::sound {

inline constexpr uint32_t kLibSnd2RpcId = 0x00090004;

class PcmServer;

class Snd2Server {
public:
    // `pcm` serves SE entries of type 5 (may be null: such an entry is then fatal).
    Snd2Server(SoundSystem& system, PcmServer* pcm);
    ~Snd2Server();
    void start();  // registers the RPC server and the 240 Hz tick
    void call(uint32_t fn, std::span<const uint8_t> send, std::span<uint8_t> receive);

    // For tests (lock held, or nothing running).
    uint32_t command_buffer() const { return cmd_buf_; }
    void tick();
    int instance_state(uint32_t handle) const;  // 1 playing, 0 none
    bool bank_loaded(unsigned slot) const { return slot < banks_.size() && banks_[slot] != nullptr; }
    void wait_idle();

    struct Bank;

private:
    struct Instance;
    struct OwnedVoice {
        unsigned core = 0, voice = 0;
        int owner = -1;  // instance id
        unsigned channel = 0, note = 0;
        uint16_t pitch = 0, vol_l = 0, vol_r = 0;
        uint64_t started = 0;
    };
    class SeqSink;

    void command(const uint32_t*& w, const uint32_t* end);
    void load_bank(unsigned slot, bool toggle, uint32_t lsn);
    void finish_load(unsigned slot, bool toggle, std::unique_ptr<Bank> bank, int32_t result);
    void unload(unsigned slot);
    void play_se(unsigned port, unsigned se, unsigned volume, unsigned pan, uint32_t handle);
    void stop_instance(Instance& in);
    void start_note(Instance& in, unsigned program, unsigned note, unsigned velocity, unsigned channel);
    void key_off(Instance& in, unsigned channel, unsigned note);
    void apply(Instance& in);
    Instance* find(uint32_t handle);
    uint32_t spu_alloc(uint32_t bytes);
    void spu_free(uint32_t address);
    void set_effect(unsigned core, unsigned mode, int16_t dl, int16_t dr, unsigned delay, unsigned feedback);

    SoundSystem& sys_;
    PcmServer* pcm_;
    bool init_ = false;
    uint32_t cmd_buf_ = 0, status_ee_ = 0;
    std::array<uint8_t, 0x140> status_{};
    bool dirty_ = false;
    std::array<std::unique_ptr<Bank>, 32> banks_;
    struct Port {
        int bank = -1;
        unsigned group_base = 0;
    };
    std::array<Port, 16> ports_{};
    std::array<double, 16> fader_{}, fader_step_{};
    std::array<int, 16> fader_ticks_{};
    std::vector<OwnedVoice> voices_;
    std::vector<std::unique_ptr<Instance>> instances_;
    int next_instance_ = 1;
    uint64_t now_ = 0;  // ticks
    bool mono_ = false;
    struct Block {
        uint32_t address, size;
        bool used;
    };
    std::vector<Block> heap_;
    std::atomic<int> loads_{0};  // bank loads in flight on the stream worker
};

}  // namespace tokyobus::sound
