// The PS2's sound processor (SPU2), natively: two cores of 24 voices each, 2 MiB of sound memory, VAG ADPCM with
// its loop flags, the ADSR envelope, volumes with sweeps, 4-point Gaussian pitch interpolation, noise, pitch
// modulation, ENDX, the IRQ address, the cores' sound data input (AutoDMA PCM), core 0 feeding core 1, and reverb.
// Output: 48 kHz stereo, 16-bit (docs/sound.md).
//
// No IOP code runs (docs/architecture.md), so nothing writes the SPU2's registers by address: the native sound
// modules (sound_*.cpp) drive it with libsd's vocabulary (sceSdSetParam / SetSwitch / SetAddr / SetCoreAttr /
// VoiceTrans / BlockTrans), the ids encoded exactly as libsd encodes them, so a module's code maps 1:1:
//   voice parameter id = (param << 8) | (voice << 1) | core     param 0..7: VOLL VOLR PITCH ADSR1 ADSR2 ENVX VOLXL VOLXR
//   core parameter id  = (param << 8) | 0x80 | core (MMIX: 0x0800 | core)    see the Param enum
//   switch id          = (switch << 8) | core                   PMON NON KON KOFF ENDX VMIXL VMIXEL VMIXR VMIXER
//   address id         = (addr << 8) | core, voice ones | voice << 1 | 0x40     ESA EEA TSA IRQA; SSA LSAX NAX
// Addresses are byte addresses into sound memory, as in libsd.
//
// Not thread-safe: one owner (SoundSystem, sound_system.hpp) serialises the guest's calls and the mixer.
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <functional>
#include <span>
#include <vector>

namespace tokyobus::sound {

// ---- VAG ADPCM: one 16-byte block is 28 samples ----
inline constexpr size_t kAdpcmBlockBytes = 16;
inline constexpr size_t kAdpcmBlockSamples = 28;
enum AdpcmFlag : uint8_t { kLoopEnd = 1, kLoopRepeat = 2, kLoopStart = 4 };

// Decodes one block; `history` is {s[-1], s[-2]}, updated.
void decode_adpcm_block(const uint8_t* block, int16_t* out28, int32_t history[2]);

// The interpolation table: 512 entries, computed (spu2.cpp), not copied. gauss[i] weighs the four taps as
// out = (g[255-p]*s[-3] + g[511-p]*s[-2] + g[256+p]*s[-1] + g[p]*s[0]) >> 15, p = the pitch counter's fraction >> 4.
const std::array<int16_t, 512>& gauss_table();

// ---- The envelope's step for a rate, as the hardware times it (shared by ADSR and volume sweeps) ----
struct EnvelopeStep {
    int32_t step = 0;      // added to the level
    uint32_t cycles = 1;   // every this many samples
};
EnvelopeStep envelope_step(unsigned rate, bool decreasing, bool exponential, int32_t level);

class Adsr {
public:
    enum class Phase : uint8_t { off, attack, decay, sustain, release };
    void key_on() { phase_ = Phase::attack, level_ = 0, counter_ = 0; }
    void key_off() { if (phase_ != Phase::off) phase_ = Phase::release, counter_ = 0; }
    void stop() { phase_ = Phase::off, level_ = 0; }
    // One sample's step with ADSR1/ADSR2 as they are now.
    void tick(uint16_t adsr1, uint16_t adsr2);
    Phase phase() const { return phase_; }
    int32_t level() const { return level_; }
    void set_level(int32_t level) { level_ = level; }

private:
    Phase phase_ = Phase::off;
    int32_t level_ = 0;
    uint32_t counter_ = 0;
};

// A volume register: fixed (bit 15 clear: bits 14-0 a signed 15-bit value, times two) or a sweep (bit 15 set: bit 14
// exponential, 13 decreasing, 12 negative phase, 6-0 the rate).
class Volume {
public:
    void set(uint16_t value);
    uint16_t reg() const { return reg_; }
    int32_t current() const { return level_; }  // -0x8000..0x7fff
    void tick();

private:
    uint16_t reg_ = 0;
    int32_t level_ = 0;
    uint32_t counter_ = 0;
};

class Spu2 {
public:
    static constexpr uint32_t kRamBytes = 2u * 1024 * 1024;
    static constexpr unsigned kCores = 2, kVoices = 24, kRate = 48000;

    enum Param : uint8_t {  // high byte of a parameter id
        kVolL = 0, kVolR, kPitch, kAdsr1, kAdsr2, kEnvx, kVolxL, kVolxR,  // per voice
        kMmix = 0x08,                                                       // core (0x0800 | core)
        kMvolL = 0x09, kMvolR, kEvolL, kEvolR, kAvolL, kAvolR, kBvolL, kBvolR, kMvolxL, kMvolxR,  // core (| 0x80)
    };
    enum Switch : uint8_t { kPmon = 0x13, kNon, kKon, kKoff, kEndx, kVmixL, kVmixEL, kVmixR, kVmixER };
    enum Addr : uint8_t { kEsa = 0x1c, kEea, kTsa, kIrqa, kSsa = 0x20, kLsax, kNax };
    enum CoreAttr : uint8_t { kEffectEnable = 1, kIrqEnable = 2, kMuteEnable = 3, kNoiseClock = 4, kSpdifMode = 5 };

    Spu2();
    // sceSdInit: everything off, volumes 0, MMIX routing everything, effect off.
    void reset();

    void set_param(uint16_t id, uint16_t value);
    uint16_t get_param(uint16_t id) const;
    void set_switch(uint16_t id, uint32_t value);
    uint32_t get_switch(uint16_t id) const;
    void set_addr(uint16_t id, uint32_t byte_address);
    uint32_t get_addr(uint16_t id) const;
    // sceSdSetCoreAttr: id = (attr << 1) | core.
    void set_core_attr(uint16_t id, uint16_t value);
    uint16_t get_core_attr(uint16_t id) const;

    // sceSdVoiceTrans (write): bytes into sound memory at `byte_address` (wrapping at 2 MiB).
    void write_ram(uint32_t byte_address, std::span<const uint8_t> bytes);
    void read_ram(uint32_t byte_address, std::span<uint8_t> bytes) const;
    std::span<const uint8_t> ram() const { return ram_; }

    // ---- Reverb (the work area is ESA..EEA of the core; registers in the public PS1/PS2 layout) ----
    struct Reverb {
        uint32_t dAPF1 = 0, dAPF2 = 0;
        int16_t vIIR = 0, vCOMB1 = 0, vCOMB2 = 0, vCOMB3 = 0, vCOMB4 = 0, vWALL = 0, vAPF1 = 0, vAPF2 = 0;
        uint32_t mLSAME = 0, mRSAME = 0, mLCOMB1 = 0, mRCOMB1 = 0, mLCOMB2 = 0, mRCOMB2 = 0;
        uint32_t dLSAME = 0, dRSAME = 0, mLDIFF = 0, mRDIFF = 0, mLCOMB3 = 0, mRCOMB3 = 0, mLCOMB4 = 0, mRCOMB4 = 0;
        uint32_t dLDIFF = 0, dRDIFF = 0, mLAPF1 = 0, mRAPF1 = 0, mLAPF2 = 0, mRAPF2 = 0;
        int16_t vLIN = 0, vRIN = 0;
        // Offsets are in 16-bit words from ESA, as the hardware's registers hold them (times 4 on the PS1: here plain).
    };
    void set_reverb(unsigned core, const Reverb& reverb) { cores_[core & 1].reverb = reverb; }
    const Reverb& reverb(unsigned core) const { return cores_[core & 1].reverb; }

    // libsd's effect presets (modes 0-9: off, room, studio A/B/C, hall, space, echo, delay, pipe). They are libsd's
    // data, not hardware: the sound system reads them at run time from the disc's own LIBSD.IRX
    // (find_effect_presets) and hands them here. regs[] are the 32 halfwords in the register order of Reverb
    // (dAPF1, dAPF2, vIIR, vCOMB1-4, vWALL, vAPF1-2, mLSAME, mRSAME, mLCOMB1, mRCOMB1, mLCOMB2, mRCOMB2, dLSAME,
    // dRSAME, mLDIFF, mRDIFF, mLCOMB3, mRCOMB3, mLCOMB4, mRCOMB4, dLDIFF, dRDIFF, mLAPF1, mRAPF1, mLAPF2, mRAPF2,
    // vLIN, vRIN); offsets and sizes in 8-byte units, as libsd keeps them.
    struct EffectPreset {
        uint32_t size = 0;                // the work area, in 8-byte units
        std::array<uint16_t, 32> regs{};
    };
    using EffectPresets = std::array<EffectPreset, 10>;
    void set_effect_presets(const EffectPresets& presets) { presets_ = presets, have_presets_ = true; }
    bool has_effect_presets() const { return have_presets_; }
    // sceSdSetEffectAttr, as libsd does it: mode & 0xff picks the preset (fatal past 9, or for 1-9 without presets);
    // the work area becomes ESA = EEA - (size*8 - 1); ECHO (7) and DELAY (8) take `delay` and `feedback` (0-127)
    // into the same-side/comb/all-pass offsets and vWALL; mode bit 0x100 clears the work area; depth goes to EVOL.
    void set_effect_attr(unsigned core, unsigned mode, int16_t depth_l, int16_t depth_r, unsigned delay, unsigned feedback);

    // ---- The cores' sound data input (AutoDMA / sceSdBlockTrans): stereo frames, played at 48 kHz ----
    size_t input_space(unsigned core) const;
    size_t input_queued(unsigned core) const;
    size_t input_push(unsigned core, const int16_t* left_right, size_t frames);
    void input_clear(unsigned core);

    // Called (from render) when a voice reads the block holding the IRQ address of a core whose IRQ is enabled.
    std::function<void(unsigned core)> on_irq;

    // Mixes `frames` stereo frames at 48 kHz.
    void render(int16_t* left_right, size_t frames);
    // One frame; left/right before the final clamp (for tests).
    void tick(int32_t& left, int32_t& right);

    // For tests and the debug overlay.
    bool voice_on(unsigned core, unsigned voice) const { return cores_[core].voices[voice].adsr.phase() != Adsr::Phase::off; }
    int32_t envelope(unsigned core, unsigned voice) const { return cores_[core].voices[voice].adsr.level(); }
    bool voice_released(unsigned core, unsigned voice) const { return cores_[core].voices[voice].adsr.phase() == Adsr::Phase::release; }

    // A development trace (TOKYOBUS_SOUND_TRACE, docs/machine.md): key ons (with the level a voice had, which a key
    // on cuts), key offs, voices ended by their data's end flag, volumes and pitches written to 0 on a sounding
    // voice, the data input's volume and clears, and the modules' commands (trace()), each line led by the output
    // frame it happened before: the frame of TOKYOBUS_WAV's file. Null: nothing is written (the default).
    void set_trace(std::FILE* file) { trace_ = file; }
    bool tracing() const { return trace_ != nullptr; }
#if defined(__GNUC__)
    __attribute__((format(printf, 2, 3)))
#endif
    void trace(const char* format, ...) const;
    uint64_t frames() const { return frames_; }

private:
    struct Voice {
        Volume vol_l, vol_r;
        uint16_t pitch = 0, adsr1 = 0, adsr2 = 0;
        Adsr adsr;
        uint32_t ssa = 0, lsa = 0, nax = 0;  // byte addresses
        bool lsa_written = false;           // LSAX written since key on: loop-start flags don't move it
        uint32_t counter = 0;               // pitch counter: 12 bits of fraction
        unsigned index = 0;                 // sample within the decoded block
        uint8_t flags = 0;                  // the current block's loop flags
        std::array<int16_t, kAdpcmBlockSamples> decoded{};
        std::array<int32_t, 4> taps{};      // the last four samples read, oldest first
        int32_t history[2] = {0, 0};
        int32_t out = 0;                    // this sample's output, for pitch modulation of the next voice
        void fetch_block(Spu2& spu, unsigned core);
    };
    struct Core {
        std::array<Voice, kVoices> voices;
        uint32_t pmon = 0, non = 0, endx = 0, vmixl = 0, vmixel = 0, vmixr = 0, vmixer = 0;
        uint32_t kon_pending = 0, koff_pending = 0;
        uint16_t mmix = 0;
        Volume mvol_l, mvol_r;
        int16_t evol_l = 0, evol_r = 0, avol_l = 0, avol_r = 0, bvol_l = 0, bvol_r = 0;
        uint16_t attr[6] = {};
        uint32_t esa = 0, eea = 0, tsa = 0, irqa = 0;
        Reverb reverb;
        bool effect_on = false;
        uint32_t reverb_pos = 0;            // words from ESA
        // The reverb runs at 24 kHz between two 39-tap low-pass filters, as the hardware's does: the 48 kHz input
        // filtered then taken every other sample, the 24 kHz output zero-stuffed back to 48 kHz then filtered.
        std::array<int32_t, 64> reverb_hist_l{}, reverb_hist_r{};  // the input, 48 kHz
        std::array<int32_t, 64> reverb_up_l{}, reverb_up_r{};      // the output, zero-stuffed to 48 kHz
        uint32_t reverb_n = 0;              // 48 kHz samples into the rings
        int32_t reverb_out_l = 0, reverb_out_r = 0;
        bool reverb_phase = false;
        std::vector<int16_t> input;         // sound data input ring (stereo frames)
        size_t input_read = 0, input_count = 0;
        int32_t noise_level = 1, noise_timer = 0;  // the core's own noise generator (its ATTR's noise clock)
    };
    void core_tick(unsigned index, int32_t ext_l, int32_t ext_r, int32_t& out_l, int32_t& out_r);
    void reverb_tick(Core& core, int32_t in_l, int32_t in_r);
    static void reverb_clear_state(Core& core);
    static uint32_t reverb_words(const Core& core);
    int16_t reverb_read(const Core& core, uint32_t word_offset) const;
    void reverb_write(Core& core, uint32_t word_offset, int32_t value);
    static int32_t noise_tick(Core& core);

    std::vector<uint8_t> ram_;
    std::array<Core, kCores> cores_;
    std::FILE* trace_ = nullptr;
    uint64_t frames_ = 0;  // output frames rendered
    EffectPresets presets_{};
    bool have_presets_ = false;
};

// Finds libsd's effect preset tables in a LIBSD.IRX image (any version laid out as libsd 2.x is: ten u32 work-area
// sizes followed by ten 0x44-byte records {u32 flags, 32 registers}, the records for modes 1-9 ending with
// vLIN = vRIN = 0x8000). Found by that structure, not by any stored value. False if it isn't there.
bool find_effect_presets(std::span<const uint8_t> image, Spu2::EffectPresets& out);

}  // namespace tokyobus::sound
