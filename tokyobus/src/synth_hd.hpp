// Sony's "HD/BD" sound banks (the hard synth's header and body), natively: what MODHSYN / SDHD read for tbg2's
// LIBSND2 (docs/sound.md, "tbg2").
//
// The layout was first written from the format's public description and then checked against all 33 banks in
// tbg2's SOUND.FPD (entries 0xf7-0x111, 0x19a-0x19f; docs/sound.md, "tbg2's banks"): the chunk order, the Head
// chunk's fields and every table below parse, every reference resolves, and the values read are plausible (base
// notes, pans 0/64/127, ADSR pairs like 0x80ff/0x5fce). Fields this reader does not use are named for orientation only.
//
// An HD file is a list of chunks, each { "IECS" (SCEI, little-endian), a 4-character type stored reversed ("sreV" is
// Vers), u32 chunk size, ... }:
//   Vers  { u16 reserved, u8 major, u8 minor }                                (the game's: 0.0, 2.0)
//   Head  { u32 header (HD) size, u32 body (BD) size, u32 program chunk, sample set chunk, sample chunk, VAG info
//           chunk, then seven more chunk words (SE timbre and others; 0xffffffff in every bank of the game) }
//           (chunk offsets are from the file's start)
//   Prog / Sset / Smpl / Vagi  { u32 max index, u32 offset[max + 1] (from the chunk's start; 0xffffffff: empty) }
//     VAG info   (8 bytes)  { u32 offset in BD, u16 sample rate, u8 attribute (bit 0: loops), u8 0xff }
//     sample set (4 + 2n)   { u8 velocity curve, u8 velocity low, u8 velocity high, u8 count n, u16 sample[n] }
//     sample     (42 bytes) { u16 VAG, u8 vel low, u8 vel cross-fade, u8 vel high, s8 vel->pitch, u8 centre,
//                  u8 curve, s8 vel->amp, u8 centre, u8 curve, u8 base note (+11), s8 detune, u8 pan (+13, 64
//                  centre), u8 group, u8 priority, u8 volume (+16), u8 reserved, u16 ADSR1 (+18), u16 ADSR2 (+20),
//                  key-follow pairs ..., u8 SPU attribute (+41: bit 0/1 dry left/right, 2/3 effect send left/right,
//                  4/5 core 0/1, neither: the core with more free voices) }
//     program    (0x24 + splits) { u32 split block offset (from the program; 0x24), u8 splits, u8 split block size
//                  (20), u8 volume, u8 pan (64 centre), s8 transpose, s8 detune, ... }
//     split      (20 bytes) { u16 sample set, u8 note low, u8 cross-fade, u8 note high, u8 number, u16 bend
//                  low/high, key-follow pitch/amp/pan pairs (+10..+15), u8 volume (+16), u8 pan (+17), s8 transpose,
//                  s8 detune }
// BD is the VAG ADPCM data, uploaded to sound memory whole; a voice plays from BD's address + the VAG's offset.
// note_on follows MODHSYN's own note-on (0x66ec: the voice set up at 0x3d2c, its registers at 0x4100/0x4598/0x47f0):
//   - level = program volume x split volume x sample volume x the set's velocity curve (0x91a4) >> 14;
//   - pan: the three pans summed about 128 and clamped to 0..127 (0x4ba0), then the channel's pan added and a linear
//     law in 63 steps a side, 128 the full gain (0x4c84);
//   - pitch: the detunes are 1/128 semitones (sceSdNote2Pitch's fine unit), a bend is value x the split's bend range
//     (low for a downward bend, high for an upward one) >> 13 in the same unit (0x479c);
//   - the sample's group (+14) cuts the channel's sounding voices of that group (0x70b4), its priority (+15) orders
//     voice stealing (0x6d50).
// The key-follow pairs and velocity cross-fades are not applied: every one of tbg2's banks has them neutral (all
// key-follow amounts 0, no cross-fade bits).
#pragma once

#include <cstdint>
#include <span>
#include <vector>

namespace tokyobus::sound {

class HdBank {
public:
    struct Vag {
        uint32_t offset = 0;  // in BD
        uint16_t rate = 0;
        bool loop = false;
    };
    struct Sample {
        uint16_t vag = 0;
        uint8_t vel_low = 0, vel_high = 127, base_note = 60, volume = 127;
        int8_t detune = 0, pan = 64;  // detune in 1/128 semitones; pan as stored (64 the centre)
        uint8_t group = 0, priority = 0;  // +14 (0: none), +15
        uint16_t adsr1 = 0x000f, adsr2 = 0x1fc0;
        uint8_t spu_attr = 0x0f;  // +41, as MODHSYN applies it at key-on (Voice::attr)
    };
    struct SampleSet {
        uint8_t curve = 0;  // the velocity curve (+0): low nibble the shape (velocity_curve), high nibble a user table
        uint8_t vel_low = 0, vel_high = 127;
        std::vector<uint16_t> samples;
    };
    struct Split {
        uint16_t sample_set = 0;
        uint8_t low = 0, high = 127, volume = 127;
        int8_t pan = 64, transpose = 0, detune = 0;  // as stored
        uint16_t bend_low = 0, bend_high = 0;  // the full bend down / up, in 1/128 semitones (tbg2: 0x100, 2 semitones)
    };
    struct Program {
        bool present = false;
        uint8_t volume = 127;
        int8_t pan = 64, transpose = 0, detune = 0;  // as stored
        std::vector<Split> splits;
    };

    // Parses an HD image. Fatal (with what is wrong) if it is not one.
    static HdBank parse(std::span<const uint8_t> hd);

    // One voice to start for a note: pitch register, volumes (0..0x3fff), envelope, start address in BD.
    struct Voice {
        uint32_t bd_offset = 0;
        uint16_t pitch = 0, vol_l = 0, vol_r = 0, adsr1 = 0, adsr2 = 0;
        uint16_t level = 0;  // the module's voice level (+0x16) before the pan: vol_l/vol_r = level x gain >> 7
        uint8_t pan = 64;    // the summed sample/split/program pan, 0..127 (+0x1e), the channel's pan still to add
        unsigned note = 0;
        uint8_t attr = 0x0f;  // the sample's SPU attribute: dry L/R (bits 0/1), effect send L/R (2/3), core (4/5)
        uint8_t group = 0, priority = 0;
        uint16_t bend_low = 0, bend_high = 0;  // the split's
        uint32_t volumes = 0;  // program x split x sample volume: level = volumes x velocity_curve(velocity, curve) >> 14
        uint8_t curve = 0;     // the sample set's curve (a sound effect's velocity can change while it sounds)
    };
    // The voices a note-on starts: every split covering the note, every sample of its set covering the velocity.
    // `pan` the channel's, 64 the centre (it may go past 0..127: the module clamps it to -0xbf..0x3f about the
    // centre), `volume` 0..127 the caller's, `cents` an added pitch offset.
    std::vector<Voice> note_on(unsigned program, unsigned note, unsigned velocity, int pan, unsigned volume, int cents) const;

    std::vector<Vag> vags;
    std::vector<Sample> samples;
    std::vector<SampleSet> sets;
    std::vector<Program> programs;
    uint32_t body_size = 0;
};

// The SPU2 pitch register for a sample recorded at `rate` Hz played `cents` away from its own note.
uint16_t pitch_for(uint32_t rate, double cents);

// MODHSYN's velocity curves (0x91a4, table at 0xbb78), by the low nibble: 0 linear, 1 128 - v, 2 v^2/127 (at least
// 1), 3 128 - that, 4 128 - (128 - v)^2/127, 5 (128 - v)^2/127, 6-9 as 0-3, 10 and up linear. Velocity 0 counts as 1.
unsigned velocity_curve(unsigned velocity, unsigned curve);

// MODHSYN's pan law (0x4c84): `pan` the voice's summed pan (0..127), `channel` the channel's pan about the centre.
// The gains are 0..128 (128 full) for the left and right.
struct PanGains {
    uint8_t left = 128, right = 128;
};
PanGains pan_gains(int pan, int channel);

// A bend (-8192..8191) in 1/128 semitones, through the split's ranges (0x479c).
int bend_fine(int bend, uint16_t low, uint16_t high);

// Chunk helpers shared by the HD and SQ readers: a chunk at `offset` whose type is `type` ("Vers", "Head", ...).
bool scei_chunk_is(std::span<const uint8_t> data, size_t offset, const char type[5]);

}  // namespace tokyobus::sound
