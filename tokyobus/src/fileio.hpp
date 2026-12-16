// The IOP's file I/O server (fileio, RPC 0x80000001), as libkernel's sceOpen/sceRead/... call it: cdrom0: files
// from the disc image, tty: writes into the log, host0: (the developers' PC) answered "no such device".
// tbg1's libkernel speaks the old protocol (IOPRP213); tbg2's (libkernl 3000, IOPRP300) the newer one, in which the
// RPC answer only accepts a request and the result comes back in a completion block plus a SIF command 0x80000011
// (docs/iop.md). Both games read rom0:ROMVER (libgraph's check of the console's ROM date) and tbg2 cdrom0:\SYSTEM.CNF;
// their data they read with sceCd*.
//
// Runtime code: no std::format here.
#pragma once

#include <cstdint>
#include <map>

#include "cdvd.hpp"

namespace tokyobus::iop {

class Iop;
struct RpcCall;

// rom0:ROMVER as a Japanese console of the games' time has it: version 1.70, Japan, console, 2003-02-06.
inline constexpr char kRomVersion[] = "0170JC20030206\n";

class FileIo {
public:
    explicit FileIo(Iop& iop);
    void install();
    void reset();

private:
    struct Open {
        enum Kind { kDisc, kTty, kRom } kind = kDisc;
        DiscFile file;  // kRom: size only, the bytes are kRomVersion
        uint32_t pos = 0;
        bool writable = false;
    };
    void old_protocol(RpcCall& c);
    void new_protocol(RpcCall& c);
    int32_t open(const std::string& path, uint32_t mode);
    // `result`: the 3000 protocol's result word (0 for the old protocol, whose word 1 is the buffer).
    int32_t read(Open& f, uint32_t buf, uint32_t size, RpcCall& c, uint32_t align = 0, uint32_t result = 0);
    int32_t close(int32_t fd);
    int32_t lseek(int32_t fd, int32_t offset, uint32_t whence);
    void complete(RpcCall& c, int32_t result);  // the 3000 protocol's completion

    uint32_t completion_area_ = 0;  // libkernl 3000: the EE's completion blocks (sent at init)

    Iop& iop_;
    std::map<int32_t, Open> files_;

};

}  // namespace tokyobus::iop
