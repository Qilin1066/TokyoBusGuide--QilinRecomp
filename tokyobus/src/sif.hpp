// The SIF (the EE's link to the IOP) as the EE sees it: its registers, its two DMA channels (SIF0 IOP->EE on DMAC
// channel 5, SIF1 EE->IOP on channel 6) and the SIF command protocol the EE's libkernel speaks over them. The IOP
// itself is not executed: tokyobus::iop::Iop (iop.hpp) answers the commands natively. docs/iop.md has the protocol
// as read from the games' own libkernel (both boot ELFs carry the same sifcmd/sifrpc code).
//
// Runtime code: no std::format here.
#pragma once

#include <array>
#include <cstdint>
#include <cstring>
#include <deque>
#include <span>
#include <vector>

namespace tokyobus::iop {

// ---- Little-endian access to guest bytes (EE and IOP are both little-endian, like every host we build for) ----
inline uint32_t rd32(const uint8_t* p) { uint32_t v; std::memcpy(&v, p, 4); return v; }
inline void wr32(uint8_t* p, uint32_t v) { std::memcpy(p, &v, 4); }
inline uint16_t rd16(const uint8_t* p) { uint16_t v; std::memcpy(&v, p, 2); return v; }
inline void wr16(uint8_t* p, uint16_t v) { std::memcpy(p, &v, 2); }

// ---- The hardware registers (EE physical addresses) ----
inline constexpr uint32_t kSifRegMscom = 0x1000F200;  // main -> sub communication word (EE writes)
inline constexpr uint32_t kSifRegSmcom = 0x1000F210;  // sub -> main (IOP writes: its command buffer's address)
inline constexpr uint32_t kSifRegMsflg = 0x1000F220;  // main -> sub flags (EE sets bits)
inline constexpr uint32_t kSifRegSmflg = 0x1000F230;  // sub -> main flags (IOP sets, EE clears by writing 1s)
inline constexpr uint32_t kSifRegCtrl = 0x1000F240;
inline constexpr uint32_t kSifRegBd6 = 0x1000F260;

// sceSifGetReg/sceSifSetReg's register numbers (syscalls 0x7a/0x79): 1-4 the hardware registers above, and
// 0x80000000 | n the kernel's 32 software registers (libkernel keeps the IOP's command buffer address in 0, its
// own sifcmd data pointer in 1, "RPC initialised" in 2).
inline constexpr uint32_t kRegMscom = 1, kRegSmcom = 2, kRegMsflg = 3, kRegSmflg = 4;
inline constexpr uint32_t kRegSoftware = 0x80000000;

// SMFLG bits.
inline constexpr uint32_t kSmflgSifInit = 0x10000;  // the IOP's SIF is up (sceSifIsAliveIop)
inline constexpr uint32_t kSmflgCmdInit = 0x20000;  // its command buffer is set (sceSifInitCmd waits for it)
inline constexpr uint32_t kSmflgBootEnd = 0x40000;  // a reboot finished (sceSifSyncIop waits for it)

// ---- SIF commands (the command id, word 2 of the 16-byte header) ----
inline constexpr uint32_t kCmdChangeSaddr = 0x80000000;  // EE->IOP: the EE's receive buffer moved
inline constexpr uint32_t kCmdSetSreg = 0x80000001;      // either way: set a software register of the other side
inline constexpr uint32_t kCmdInitCmd = 0x80000002;      // EE->IOP: opt 0: here is my receive buffer; opt 1: RPC init
inline constexpr uint32_t kCmdReset = 0x80000003;        // EE->IOP: reboot ("rom0:UDNL <image>")
inline constexpr uint32_t kCmdRpcEnd = 0x80000008;       // IOP->EE: a bind/call/rdata finished
inline constexpr uint32_t kCmdRpcBind = 0x80000009;
inline constexpr uint32_t kCmdRpcCall = 0x8000000A;
inline constexpr uint32_t kCmdRpcRdata = 0x8000000C;     // EE->IOP: copy IOP memory to the EE (sceSifGetOtherData)

inline constexpr uint32_t kMaxPacket = 0x70;  // sceSifSendCmd's largest packet

// One sceSifDmaData, as sceSifSetDma (syscall 0x77) is given an array of them in EE memory.
struct SifDmaTransfer {
    uint32_t data;  // EE address
    uint32_t addr;  // IOP address
    uint32_t size;  // bytes
    uint32_t attr;  // 0x4: interrupt the IOP when done, 0x40: end of the chain (ERT)
};

// One packet for the EE, and the EE memory the IOP writes before it (RPC receive data, file data, ...): what
// SIF0 carries. Delivered whole, in order, one per DMAC channel 5 interrupt.
struct SifReply {
    uint64_t due = 0;  // EE cycle (Iop::poll's clock) from which it may be delivered
    std::vector<std::pair<uint32_t, std::vector<uint8_t>>> writes;      // (EE address, bytes), before the packet
    std::vector<std::pair<uint32_t, std::vector<uint8_t>>> iop_writes;  // (IOP address, bytes), before the packet
    std::array<uint8_t, kMaxPacket> packet{};
    uint32_t size = 0;  // the packet's bytes (16-byte multiple); 0: writes only, no packet, no interrupt
};

// The registers and the queue of packets going to the EE. The command processing is Iop's (iop.cpp).
struct SifState {
    uint32_t mscom = 0, smcom = 0, msflg = 0, smflg = 0, ctrl = 0, bd6 = 0;
    std::array<uint32_t, 32> sreg{};  // the EE kernel's software registers
    uint32_t ee_rx = 0;               // the EE's command receive buffer (0: not told yet)
    bool sif0_armed = false;          // the EE's channel 5 chain is set (sceSifSetDChain) and may take a packet
    std::deque<SifReply> replies;
    int32_t next_dma_id = 1;
};

}  // namespace tokyobus::iop
