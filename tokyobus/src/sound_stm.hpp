// tbg2's LIBSTM.IRX ("Stream driver"), natively: SIF RPC server 0x00020005, the command in fn & ~0xf, arguments as
// u32 words of the send buffer, the result in word 0 of a 0x40-byte answer (docs/sound.md, "tbg2: LIBSTM").
//
// Streams are read from the disc at once (the native disc is fast and the call's answer is delivered with the data),
// so there is no IOP ring and nothing pending: abort and flush have nothing to do. The game also uses fn 0x20 as an
// IOP heap allocator (EE 0x1bbb90): served from the IOP heap (SoundIop).
//
// Verified from the EE's code: the per-handle status area (fn 0x10) holds the handle in word 0 of its 64 bytes
// (EE 0x1bc0b0 checks it before every call). Unverified (the module's read queue was not followed through): what the
// two EE flag words of a read (fn 0x70/0x100) receive (here: the request's sequence number, once the data is
// there) and words 1-2 of a read's answer (here: the bytes asked and the bytes missing).
#pragma once

#include <array>
#include <cstdint>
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
    };
    const Stream* stream(uint32_t handle) const;

private:
    Stream* find(uint32_t handle);
    int32_t open(uint32_t handle_hint, const std::string& name, uint32_t lba, uint32_t size);
    int32_t read_to_ee(Stream& s, uint32_t ee, uint32_t size);
    void write_status(const Stream& s, bool open);

    SoundSystem& sys_;
    std::array<Stream, 16> streams_{};
    uint32_t sequence_ = 1;
    uint32_t status_ee_ = 0;  // fn 0x10's per-handle status area (64 bytes a slot)
};

}  // namespace tokyobus::sound
