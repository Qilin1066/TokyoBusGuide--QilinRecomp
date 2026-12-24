// tbg2's LIBSTM.IRX ("Stream driver"), natively: SIF RPC server 0x00020005, the command in fn & ~0xf, arguments as
// u32 words of the send buffer, the result in word 0 of a 0x40-byte answer (docs/sound.md, "tbg2: LIBSTM").
//
// A read's data comes with the call's answer (read on part G's host thread while the guest runs on: SoundIop::
// ee_write_read), so there is no IOP ring and nothing pending: abort and flush have nothing to do. The game also uses fn 0x20 as an
// IOP heap allocator (EE 0x1bbb90): served from the IOP heap (SoundIop).
//
// Read from LIBSTM.IRX (its RPC switch at 0x3fe8, the status writer 0x6040/0x5e94) and the EE library (0x1bb8a8..
// 0x1bd300): fn 0x10 gives the EE status area; its first 64 bytes are the module's own, then one 64-byte record per
// stream slot at +0x40 + slot * 64 (the EE's pointer at 0x206218), which the module DMAs whenever it changes:
//   +0x00 handle   +0x04 file size   +0x08 bytes moved   +0x0c buffer state (0 here)   +0x10 stream state (0 idle)
//   +0x14 the last request's number (the EE's, even): | 1 while the module works on it, cleared when it is done
//   +0x18 bytes of the request available (only read for the fix-ups below; 0 here)
// A read (fn 0x70/0x100) {handle, EE buffer, size, two EE fix-up buffers, number[, seek offset, whence]} answers
// {bytes, fix-up count, fix-ups {source, offset, bytes, destination} x count}: the module moves 64-byte-aligned middle
// parts itself and the unaligned head and tail through the fix-up buffers, which the EE copies out at completion
// (0x1bc9b8). Natively the data lands exactly where asked, so the answer has no fix-ups. A scatter read (fn 0xd0)
// {handle, number, count, 0, entries {EE buffer, size, file offset or 0xffffffff (go on), -} x count} (64-byte
// aligned and sorted by offset, by the EE at 0x1bc258) answers 64 zero bytes; done when +0x14 holds its number (EE
// 0x1bcb60).
// Not followed (0 in the record): the buffer and stream states and +0x18.
#pragma once

#include <array>
#include <cstdint>
#include <mutex>
#include <string>

#include "sound_system.hpp"

namespace tokyobus::sound {

inline constexpr uint32_t kLibStmRpcId = 0x00020005;

class StmServer {
public:
    explicit StmServer(SoundSystem& system) : sys_(system) {}
    void start();  // registers the RPC server
    void call(uint32_t fn, std::span<const uint8_t> send, std::span<uint8_t> receive);

    struct Stream {
        uint32_t handle = 0;  // (sequence << 4) | slot; 0: free
        uint32_t lba = 0, size = 0;
        uint64_t pos = 0;
        uint32_t param = 0;
        uint32_t request = 0;  // the last request's number (status +0x14)
    };
    const Stream* stream(uint32_t handle) const;

private:
    Stream* find(uint32_t handle);
    int32_t open(uint32_t handle_hint, const std::string& name, uint32_t lba, uint32_t size);
    int32_t read_to_ee(std::unique_lock<std::mutex>& lock, Stream& s, uint32_t ee, uint32_t size);
    void write_status(const Stream& s, bool open);  // the stream's 64-byte record (open: else all zero)

    SoundSystem& sys_;
    std::array<Stream, 16> streams_{};
    uint32_t sequence_ = 1;
    uint32_t status_ee_ = 0;  // fn 0x10's per-handle status area (64 bytes a slot)
};

}  // namespace tokyobus::sound
