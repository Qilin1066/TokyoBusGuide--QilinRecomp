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
// How MODHSYN turns these into volumes and pitches (note_on) is this file's reading, not the module's (unverified).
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
        int8_t detune = 0, pan = 0;  // pan: -64..63 around the centre (sample pan 64 = centre)
        uint16_t adsr1 = 0x000f, adsr2 = 0x1fc0;
        uint8_t spu_attr = 0x0f;  // +41, as MODHSYN applies it at key-on (Voice::attr)
    };
    struct SampleSet {
        uint8_t vel_low = 0, vel_high = 127;
        std::vector<uint16_t> samples;
    };
    struct Split {
        uint16_t sample_set = 0;
        uint8_t low = 0, high = 127, volume = 127;
        int8_t pan = 0, transpose = 0, detune = 0;
        uint16_t bend_low = 0, bend_high = 0;
    };
    struct Program {
        bool present = false;
        uint8_t volume = 127;
        int8_t pan = 0, transpose = 0, detune = 0;
        std::vector<Split> splits;
    };

    // Parses an HD image. Fatal (with what is wrong) if it is not one.
    static HdBank parse(std::span<const uint8_t> hd);

    // One voice to start for a note: pitch register, volumes (0..0x3fff), envelope, start address in BD.
    struct Voice {
        uint32_t bd_offset = 0;
        uint16_t pitch = 0, vol_l = 0, vol_r = 0, adsr1 = 0, adsr2 = 0;
        unsigned note = 0;
        uint8_t attr = 0x0f;  // the sample's SPU attribute: dry L/R (bits 0/1), effect send L/R (2/3), core (4/5)
    };
    // The voices a note-on starts: every split covering the note, every sample of its set covering the velocity.
    // `pan` 0..127 (64 the centre), `volume` 0..127 the caller's, `cents` an added pitch offset.
    std::vector<Voice> note_on(unsigned program, unsigned note, unsigned velocity, int pan, unsigned volume, int cents) const;

    std::vector<Vag> vags;
    std::vector<Sample> samples;
    std::vector<SampleSet> sets;
    std::vector<Program> programs;
    uint32_t body_size = 0;
};

// The SPU2 pitch register for a sample recorded at `rate` Hz played `cents` away from its own note.
uint16_t pitch_for(uint32_t rate, double cents);

// Chunk helpers shared by the HD and SQ readers: a chunk at `offset` whose type is `type` ("Vers", "Head", ...).
bool scei_chunk_is(std::span<const uint8_t> data, size_t offset, const char type[5]);

}  // namespace tokyobus::sound
