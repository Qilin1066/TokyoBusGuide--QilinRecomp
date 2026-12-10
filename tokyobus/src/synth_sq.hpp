// Sony's "SQ" sequences (the PS2 sound tools' MIDI-like format, played on the IOP by MODMIDI/MODSESQ for tbg2's
// LIBSND2), natively: a reader and a player that turns the events into note-on/off and controller calls.
//
// Written from the format's public description, not from any of the game's files (tbg2's SOUND.FPD is not readable
// on the image at hand). Unverified parts are marked here and in docs/sound.md.
//
// An SQ file is SCEI chunks like an HD file (synth_hd.hpp): Vers, then the sequence header, then
//   Midi { u32 max index, u32 offset[max + 1] (from the chunk; 0xffffffff: none) }, each block
//        { u32 event data offset (from the block), u16 division (ticks per quarter note), ... }
// and the event data is a single standard-MIDI track: delta times as variable-length numbers, running status,
// meta events (0xff 0x51 tempo, 0xff 0x2f end), SysEx skipped. Loops (unverified): the NRPN number written with
// controller 99 marks them, 20 the loop start and 30 the loop end (jump back to the start, for ever).
#pragma once

#include <array>
#include <cstdint>
#include <span>
#include <vector>

namespace tokyobus::sound {

struct SqSequence {
    size_t start = 0;            // the first event's offset in the file
    unsigned division = 480;     // ticks per quarter note
};

// The sequences of an SQ image, by index (index with no sequence: start 0). Fatal if it is not an SQ image.
std::vector<SqSequence> parse_sq(std::span<const uint8_t> sq);

class SqPlayer {
public:
    struct Sink {
        virtual ~Sink() = default;
        virtual void note_on(unsigned channel, unsigned note, unsigned velocity) = 0;
        virtual void note_off(unsigned channel, unsigned note) = 0;
        virtual void program(unsigned channel, unsigned program) = 0;
        virtual void control(unsigned channel, unsigned controller, unsigned value) = 0;
        virtual void bend(unsigned channel, int value) = 0;  // -8192..8191
    };

    SqPlayer(std::span<const uint8_t> data, const SqSequence& sequence);
    // Plays `seconds` more. False once the sequence has ended (its end event, or the data's end).
    bool advance(double seconds, Sink& sink);
    bool ended() const { return ended_; }

private:
    uint32_t number();
    uint8_t byte();
    void event(Sink& sink);

    std::span<const uint8_t> d_;
    size_t pos_ = 0;
    unsigned division_ = 480;
    double us_per_quarter_ = 500000;
    double ticks_to_next_ = 0;  // ticks still to wait before the event at pos_
    uint8_t status_ = 0;
    bool ended_ = false;
    uint8_t nrpn_ = 0;
    size_t loop_pos_ = 0;
    bool have_loop_ = false;
};

}  // namespace tokyobus::sound
