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
// docs/sound.md (SE entry bytes beyond type/program/note/volume/group, pitch command mode 0's unit, the output mode
// values, the init struct's effect words) are not read from the module. The effect command (op 13) and the voices'
// sends are: the mode is libsd's own (MODHSYN's table is the identity), changed through a fade of the depth, and each
// voice's dry and effect sends and its core come from its HD sample's SPU attribute (docs/sound.md).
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
    // MODHSYN's voice (0x66ec): free (owner < 0, in the order freed), waiting for its key-on (pending: the voice it
    // took is still above 1000 of envelope, 0x393c), or playing: held, or released by its note-off.
    struct OwnedVoice {
        unsigned core = 0, voice = 0;
        int owner = -1;  // instance id
        unsigned channel = 0, note = 0;
        uint16_t pitch = 0, level = 0;
        uint32_t volumes = 0;  // program x split x sample volume, and the set's curve: an SE's level at a new velocity
        uint8_t curve = 0;
        uint8_t pan = 64, group = 0, priority = 0;
        uint16_t bend_low = 0, bend_high = 0;
        bool pending = false, released = false;
        bool se = false;  // an HD note sound effect's (MODHSYN's SE ports, voice +0x57 = 1), not a sequence's
        uint64_t started = 0;  // the key-on's tick
        uint64_t on_order = 0; // the order of key-ons (the module's playing lists are in that order)
        uint64_t freed = 0;    // the order it was freed in (the allocator takes the one freed longest ago)
        // For the key-on once the voice is quiet.
        uint32_t ssa = 0;
        uint16_t adsr1 = 0, adsr2 = 0;
        uint8_t attr = 0x0f;
    };
    void key_on(OwnedVoice& v);
    void free_voice(OwnedVoice& v);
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
    int instance_level(const Instance& in) const;
    void send_level(Instance& in);
    Instance* find(uint32_t handle);
    Instance* find_id(int id);
    uint32_t spu_alloc(uint32_t bytes);
    void spu_free(uint32_t address);
    void set_effect(unsigned core, unsigned mode, int16_t dl, int16_t dr, unsigned delay, unsigned feedback);
    void effect_command(unsigned core, unsigned mode, unsigned dl, unsigned dr, unsigned delay, unsigned feedback);
    void effect_tick(unsigned core);

    // The module's effect state per core (module 0x38f8 sets it, 0x192c steps it each tick): a new mode, delay or
    // feedback fades the depth out over 100 ticks (the master fader), waits 4 ticks at 0, then sets the effect (the
    // work area cleared) and fades back in over 100; depths alone move over 10 ticks. 16.16 linear faders.
    struct Fader {
        int32_t value = 0, target = 0, step = 0;
        void set(int32_t to, int32_t ticks);
        bool advance();
        int32_t get() const { return value / 0x10000; }
    };
    struct Effect {
        int target = 0;  // the mode to set once faded out, -1 none (0 at start: the module's zeroed state)
        int mode = 0, wait = 0;
        Fader delay, feedback, depth_l, depth_r, master;
    };
    std::array<Effect, 2> effect_{};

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
    std::array<Fader, 16> fader_{};  // 0x5a14: the faders the SAF entries' byte 9 names
    std::vector<OwnedVoice> voices_;
    unsigned se_cap_ = 0;  // MODHSYN export 19: the SE ports' voices at most (LIBSND2: its voices - 8; 0 none)
    std::vector<std::unique_ptr<Instance>> instances_;
    int next_instance_ = 1;
    uint64_t now_ = 0;  // ticks
    uint64_t order_ = 0;  // key-ons and frees, in order
    bool mono_ = false;
    unsigned mute_ = 0;  // TOKYOBUS_SOUND_MUTE: bit 0 sequences, 1 HD note SEs, 2 PCM streams
    struct Block {
        uint32_t address, size;
        bool used;
    };
    std::vector<Block> heap_;
    std::atomic<int> loads_{0};  // bank loads in flight on the stream worker
};

}  // namespace tokyobus::sound
