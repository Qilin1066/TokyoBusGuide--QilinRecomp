// fileio (fileio.hpp, docs/iop.md for the request layouts).
#include "fileio.hpp"

#include <algorithm>
#include <cctype>
#include <cstring>
#include <string>
#include <vector>

#include "iop.hpp"
#include "qilin/rt/report.hpp"

namespace tokyobus::iop {

namespace rt = qilin::rt;

// The IOP's error numbers as fileio returns them (negated).
inline constexpr int32_t kEnoent = -2, kEbadf = -9, kEacces = -13, kEnodev = -19, kEmfile = -24;

FileIo::FileIo(Iop& iop) : iop_(iop) {}

void FileIo::reset() {
    files_.clear();
    next_fd_ = 3;
    completion_area_ = 0;
}

void FileIo::install() {
    reset();
    iop_.add_server({0x80000001, 0x1000, [this](RpcCall& c) {
                         if (iop_.config().game == Game::kTbg1) old_protocol(c);
                         else new_protocol(c);
                     }, "fileio"});
}

int32_t FileIo::open(const std::string& path, uint32_t mode) {
    const size_t colon = path.find(':');
    if (colon == std::string::npos) rt::fatal("IOP: sceOpen(\"%s\"): no device", path.c_str());
    std::string dev = path.substr(0, colon);
    for (char& ch : dev) ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
    while (!dev.empty() && std::isdigit(static_cast<unsigned char>(dev.back()))) dev.pop_back();
    if (files_.size() >= 32) return kEmfile;
    if (dev == "host") {
        rt::log("IOP: sceOpen(\"%s\"): no host PC, no such device", path.c_str());
        return kEnodev;
    }
    if (dev == "rom") {
        std::string file = path.substr(colon + 1);
        for (char& ch : file) ch = static_cast<char>(std::toupper(static_cast<unsigned char>(ch)));
        if (file != "ROMVER") {
            rt::log("IOP: sceOpen(\"%s\"): only rom0:ROMVER is provided", path.c_str());
            return kEnoent;
        }
        Open f{Open::kRom, {}, 0};
        f.file.size = sizeof kRomVersion;  // with its NUL, as the ROM's file ends
        files_[next_fd_] = f;
        return next_fd_++;
    }
    if (dev == "tty") {
        files_[next_fd_] = Open{Open::kTty, {}, 0};
        return next_fd_++;
    }
    if (dev != "cdrom") rt::fatal("IOP: sceOpen(\"%s\"): device %s is not provided", path.c_str(), dev.c_str());
    if ((mode & 3) != 1) return kEacces;  // the disc is read-only
    const auto f = iop_.cdvd().disc().find(path);
    if (!f || f->directory) {
        rt::log("IOP: sceOpen(\"%s\"): not on the disc", path.c_str());
        return kEnoent;
    }
    files_[next_fd_] = Open{Open::kDisc, *f, 0};
    return next_fd_++;
}

int32_t FileIo::read(Open& f, uint32_t buf, uint32_t size, RpcCall& c) {
    if (f.kind == Open::kTty) return kEbadf;
    const uint32_t n = f.pos >= f.file.size ? 0 : std::min(size, f.file.size - f.pos);
    if (n != 0 && f.kind == Open::kRom) {
        c.ee_write(buf, std::span<const uint8_t>(reinterpret_cast<const uint8_t*>(kRomVersion) + f.pos, n));
        f.pos += n;
    } else if (n != 0) {
        const uint32_t first = f.pos / kSectorSize, last = (f.pos + n - 1) / kSectorSize;
        std::vector<uint8_t> sectors(uint64_t{last - first + 1} * kSectorSize);
        iop_.cdvd().disc().read(f.file.lsn + first, last - first + 1, sectors.data());
        c.ee_write(buf, std::span<const uint8_t>(sectors.data() + f.pos % kSectorSize, n));
        f.pos += n;
    }
    return static_cast<int32_t>(n);
}

int32_t FileIo::close(int32_t fd) { return files_.erase(fd) ? 0 : kEbadf; }

int32_t FileIo::lseek(int32_t fd, int32_t offset, uint32_t whence) {
    const auto it = files_.find(fd);
    if (it == files_.end() || it->second.kind == Open::kTty) return kEbadf;
    Open& f = it->second;
    int64_t pos = 0;
    switch (whence) {
    case 0: pos = offset; break;
    case 1: pos = int64_t{f.pos} + offset; break;
    case 2: pos = int64_t{f.file.size} + offset; break;
    default: return -22;
    }
    if (pos < 0 || pos > 0x7FFFFFFF) return -22;
    f.pos = static_cast<uint32_t>(pos);
    return static_cast<int32_t>(f.pos);
}

void FileIo::old_protocol(RpcCall& c) {
    switch (c.fn) {
    case 0x00:  // open: {int mode; int ?; char name[1024]}
        c.ret(0, static_cast<uint32_t>(open(c.str(8, 1024), c.arg(0))));
        return;
    case 0x01:  // close: {int fd}
        c.ret(0, static_cast<uint32_t>(close(static_cast<int32_t>(c.arg(0)))));
        return;
    case 0x02: {  // read: {int fd; void* buf; int size; EE align fix-up record}
        const auto it = files_.find(static_cast<int32_t>(c.arg(0)));
        if (it == files_.end()) { c.ret(0, static_cast<uint32_t>(kEbadf)); return; }
        const int32_t n = read(it->second, c.arg(4), c.arg(8), c);
        // The fix-up record {size1, size2, dest1, dest2, src1[64], src2[64]}: nothing to fix, all was written.
        const uint8_t zero[8] = {};
        if (const uint32_t align = c.arg(0xC)) c.ee_write(align, zero);
        c.ret(0, static_cast<uint32_t>(n));
        return;
    }
    case 0x03: {  // write: {int fd; void* buf; int size; int head; u8 head_data[16]}
        const auto it = files_.find(static_cast<int32_t>(c.arg(0)));
        const uint32_t size = c.arg(8);
        if (it == files_.end() || it->second.kind != Open::kTty) {
            c.ret(0, static_cast<uint32_t>(kEbadf));
            return;
        }
        const uint8_t* p = iop_.ee_ptr(c.arg(4), size);  // the head bytes are the same as the buffer's
        std::string text(reinterpret_cast<const char*>(p), size);
        while (!text.empty() && (text.back() == '\n' || text.back() == '\0')) text.pop_back();
        if (!text.empty()) rt::log("tty: %s", text.c_str());
        c.ret(0, size);
        return;
    }
    case 0x04:  // lseek: {int fd; int offset; int whence}
        c.ret(0, static_cast<uint32_t>(lseek(static_cast<int32_t>(c.arg(0)), static_cast<int32_t>(c.arg(4)), c.arg(8))));
        return;
    case 0xFF: c.ret(0, 0); return;  // init
    default: rt::fatal("IOP: fileio function 0x%x is not implemented", c.fn);
    }
}

// libkernl 3000 (tbg2, read at 0x10bb68..0x10c920): every request starts {EE semaphore, EE result address, result
// size, fd or mode}; the RPC answer's word 0 only says "accepted" (non-zero; 0 makes the EE return -EAGAIN). The
// result goes in a completion block {semaphore, function, EE destination, size, result[size], function data} at the
// EE area init gave (mode 0: block 0 always), then SIF command 0x80000011; libkernl's handler (0x10b630) copies the
// result to the destination, fixes up a read's unaligned head and tail (sizes @0x14/@0x18: 0 here, the data went
// straight to the buffer) and signals the semaphore the caller waits on.
void FileIo::complete(RpcCall& c, int32_t result) {
    if (completion_area_ == 0) rt::fatal("IOP: fileio (libkernl 3000) request 0x%x before its init", c.fn);
    const uint32_t size = c.arg(8);
    if (size != 4) rt::fatal("IOP: fileio (libkernl 3000) function 0x%x wants a %u-byte result", c.fn, size);
    uint8_t block[0x24] = {};
    wr32(block + 0x00, c.arg(0));  // the semaphore
    wr32(block + 0x04, c.fn);
    wr32(block + 0x08, c.arg(4));  // where the result goes
    wr32(block + 0x0C, size);
    wr32(block + 0x10, static_cast<uint32_t>(result));
    c.ret(0, 1);  // accepted
    // Delivered before the RPC's end (queued first): the EE's waits find the semaphore already signalled.
    iop_.send_command(0x80000011, {}, 0, {{completion_area_, std::vector<uint8_t>(block, block + sizeof block)}},
                      c.delay);
}

void FileIo::new_protocol(RpcCall& c) {
    switch (c.fn) {
    case 0xFF:  // init {EE completion area, its second block}: the server's version tag ("3000"), then a mode word
        if (c.recv.size() < 8) rt::fatal("IOP: fileio init's receive buffer is %zu bytes", c.recv.size());
        completion_area_ = c.arg(0);
        std::memcpy(c.recv.data(), "3000", 4);
        c.ret(4, 0);  // mode 0: one completion block (2 would index them by the packet's word 3)
        return;
    case 0x00: {  // open {sema, result, 4, mode, ?, name[1024] @0x14, EE file slot @0x414}
        const uint32_t mode = c.arg(0xC);
        if (mode & 0x8000) rt::fatal("IOP: fileio (libkernl 3000): asynchronous open is not implemented");
        complete(c, open(c.str(0x14, 1024), mode));
        return;
    }
    case 0x01:  // close {sema, result, 4, fd, slot}
        complete(c, close(static_cast<int32_t>(c.arg(0xC))));
        return;
    case 0x02: {  // read {sema, result, 4, fd, EE buffer, size, -, slot}
        const auto it = files_.find(static_cast<int32_t>(c.arg(0xC)));
        if (it == files_.end()) { complete(c, kEbadf); return; }
        const uint32_t size = c.arg(0x14);
        const int32_t n = read(it->second, c.arg(0x10), size, c);
        if (it->second.kind == Open::kDisc) c.delay = iop_.cdvd().read_cycles(size);
        complete(c, n);
        return;
    }
    case 0x04:  // lseek {sema, result, 4, fd, offset, whence, slot}
        complete(c, lseek(static_cast<int32_t>(c.arg(0xC)), static_cast<int32_t>(c.arg(0x10)), c.arg(0x14)));
        return;
    default: rt::fatal("IOP: fileio (libkernl 3000 protocol) function 0x%x is not implemented", c.fn);
    }
}

}  // namespace tokyobus::iop
