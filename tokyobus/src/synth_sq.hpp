// Sony's "SQ" sequences (the PS2 sound tools' MIDI-like format, played on the IOP by MODMIDI for tbg2's LIBSND2),
// natively: a reader and a player that turns the events into note-on/off and controller calls.
//
// Checked against the 27 SQ chunks in tbg2's SOUND.FPD (docs/sound.md, "tbg2's banks") and MODMIDI.IRX's code:
// every sequence parses to its end-of-track event at the chunk's end with the rules below.
//
// An SQ file is SCEI chunks like an HD file (synth_hd.hpp):
//   Vers  { u16 reserved, u8 major, u8 minor }
//   Sequ  { u32 SQ size, u32 0xffffffff, u32 Midi chunk (from the file's start), u32 0xffffffff, u32 0xffffffff }
//   Midi  { u32 max index, u32 offset[max + 1] (from the chunk; 0xffffffff: none) }, each block
//         { u32 event data offset (from the block; 6), u16 division (ticks per quarter note; the game's 480) }
// The event data is one MIDI track, delta time first, with Sony's two space savers:
//   - a note-off (0x8n) has one data byte (the note), no velocity;
//   - when an event's last data byte has bit 7 set, no delta time follows: the next event comes at once. The data
//     bytes are their low 7 bits.
// Running status, meta events (0xff type, variable length; 0x51 tempo, 0x2f end; a delta always follows).
// Loops are NRPNs (MODMIDI 0x7c4): controller 99 = 0 then data entry (6) = id marks a loop start just after it;
// 99 = 1, 6 = id, 38 = count jumps back to that loop's start: count 0 for ever, else count more times.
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
    uint8_t data_byte();  // a data byte: its low 7 bits; bit 7 says no delta time follows
    void event(Sink& sink);
    void nrpn(unsigned controller, unsigned value);

    std::span<const uint8_t> d_;
    size_t pos_ = 0;
    unsigned division_ = 480;
    double us_per_quarter_ = 500000;
    double ticks_to_next_ = 0;  // ticks still to wait before the event at pos_
    uint8_t status_ = 0;
    bool no_delta_ = false;     // the last data byte had bit 7 set
    bool ended_ = false;
    // NRPN state (MODMIDI's: 0xff = not set).
    uint8_t nrpn_msb_ = 0xff, nrpn_lsb_ = 0xff, entry_msb_ = 0xff, entry_lsb_ = 0xff;
    struct Loop {
        uint8_t id = 0xff, count = 0xff;  // count 0xff: not yet counting
        size_t pos = 0;
        uint8_t status = 0;
        bool no_delta = false;
    };
    std::array<Loop, 8> loops_{};
};

}  // namespace tokyobus::sound
