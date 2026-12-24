// fileio (fileio.hpp, docs/iop.md for the request layouts).
#include "fileio.hpp"

#include <algorithm>
#include <cctype>
#include <cstring>
#include <string>
#include <utility>
#include <vector>

#include "iop.hpp"
#include "qilin/rt/report.hpp"

namespace tokyobus::iop {

namespace rt = qilin::rt;

// The IOP's error numbers as fileio returns them (negated).
inline constexpr int32_t kEnoent = -2, kEbadf = -9, kEacces = -13, kEfault = -14, kEnodev = -19,
                         kEinval = -22, kEmfile = -24;
inline constexpr uint32_t kReadOnly = 1, kWriteOnly = 2, kAccessMask = 3;
inline constexpr uint32_t kMutatingFlags = 0x0100 | 0x0200 | 0x0400 | 0x0800;  // append, create, truncate, exclusive
inline constexpr uint32_t kCompletionSize = 0x24;

namespace {
bool ee_buffer(uint32_t address, uint32_t size) {
    return Iop::ee_physical(address) != 0 && Iop::ee_range(address, size);
}

bool has_path(const RpcCall& c, size_t offset) {
    if (offset >= c.send.size()) return false;
    const auto path = c.send.subspan(offset).first(std::min<size_t>(1024, c.send.size() - offset));
    return path.front() != 0 && std::ranges::find(path, uint8_t{0}) != path.end();
}
}  // namespace

FileIo::FileIo(Iop& iop) : iop_(iop) {}

void FileIo::reset() {
    files_.clear();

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
    if (colon == std::string::npos) return kEnodev;
    std::string dev = path.substr(0, colon);
    for (char& ch : dev) ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
    size_t unit = dev.size();
    while (unit > 0 && dev[unit - 1] >= '0' && dev[unit - 1] <= '9') --unit;
    const bool nonzero_unit = dev.find_first_not_of('0', unit) != std::string::npos;
    dev.resize(unit);
    if (files_.size() >= 32) return kEmfile;
    const auto add = [&](Open file) {
        int32_t fd = 3;
        while (files_.contains(fd)) ++fd;
        files_.emplace(fd, std::move(file));
        return fd;
    };
    if (dev == "host") {
        rt::log("IOP: sceOpen(\"%s\"): no host PC, no such device", path.c_str());
        return kEnodev;
    }
    if (dev == "rom") {
        if (nonzero_unit) return kEnodev;
        if ((mode & kAccessMask) != kReadOnly || (mode & kMutatingFlags)) return kEacces;
        std::string file = path.substr(colon + 1);
        for (char& ch : file) ch = static_cast<char>(std::toupper(static_cast<unsigned char>(ch)));
        if (file != "ROMVER") {
            rt::log("IOP: sceOpen(\"%s\"): only rom0:ROMVER is provided", path.c_str());
            return kEnoent;
        }
        Open f{Open::kRom, {}, 0};
        f.file.size = sizeof kRomVersion;  // with its NUL, as the ROM's file ends
        return add(std::move(f));
    }
    if (dev == "tty") {
        if (!(mode & kAccessMask)) return kEinval;
        return add(Open{Open::kTty, {}, 0, (mode & kWriteOnly) != 0});
    }
    if (dev != "cdrom" || nonzero_unit) return kEnodev;
    if ((mode & kAccessMask) != kReadOnly || (mode & kMutatingFlags)) return kEacces;
    const auto f = iop_.cdvd().disc().find(path);
    if (!f || f->directory) {
        rt::log("IOP: sceOpen(\"%s\"): not on the disc", path.c_str());
        return kEnoent;
    }
    return add(Open{Open::kDisc, *f, 0});
}

int32_t FileIo::read(Open& f, uint32_t buf, uint32_t size, RpcCall& c, uint32_t align, uint32_t result) {
    if (f.kind == Open::kTty) return kEbadf;
    if (size > INT32_MAX) return kEinval;
    const uint32_t n = f.pos >= f.file.size ? 0 : std::min(size, f.file.size - f.pos);
    if (n && (!ee_buffer(buf, n) || (align && Iop::ee_overlap(buf, n, align, 8)))) return kEfault;
    // (The 3000 protocol: the data mustn't land on its completion block or its result word.)
    if (result && (Iop::ee_overlap(buf, n, completion_area_, kCompletionSize) || Iop::ee_overlap(buf, n, result, 4)))
        return kEfault;
    if (n != 0 && f.kind == Open::kRom) {
        c.ee_write(buf, std::span<const uint8_t>(reinterpret_cast<const uint8_t*>(kRomVersion) + f.pos, n));
        f.pos += n;
    } else if (n != 0) {
        const uint32_t first = f.pos / kSectorSize, last = (f.pos + n - 1) / kSectorSize;
        // Read on the IOP's host thread; the answer waits for it (Cdvd::read_for).
        iop_.cdvd().read_for(c, false, buf, f.file.lsn + first, last - first + 1, f.pos % kSectorSize, n);
        c.delay = iop_.cdvd().read_cycles(uint64_t{last - first + 1} * kSectorSize);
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
    default: return kEinval;
    }
    if (pos < 0 || pos > INT32_MAX) return kEinval;
    f.pos = static_cast<uint32_t>(pos);
    return static_cast<int32_t>(f.pos);
}

void FileIo::old_protocol(RpcCall& c) {
    if (c.recv.size() < 4) return;
    const auto reply = [&](int32_t code) { c.ret(0, static_cast<uint32_t>(code)); };
    switch (c.fn) {
    case 0x00:  // open: {int mode; int ?; char name[1024]}
        reply(has_path(c, 8) ? open(c.str(8, 1024), c.arg(0)) : kEinval);
        return;
    case 0x01:  // close: {int fd}
        reply(c.send.size() >= 4 ? close(static_cast<int32_t>(c.arg(0))) : kEinval);
        return;
    case 0x02: {  // read: {int fd; void* buf; int size; EE align fix-up record}
        if (c.send.size() < 16) { reply(kEinval); return; }
        const auto it = files_.find(static_cast<int32_t>(c.arg(0)));
        if (it == files_.end()) { reply(kEbadf); return; }
        const uint32_t align = c.arg(0xC);
        if (align && !ee_buffer(align, 8)) { reply(kEfault); return; }
        const int32_t n = read(it->second, c.arg(4), c.arg(8), c, align);
        // The fix-up record {size1, size2, dest1, dest2, src1[64], src2[64]}: nothing to fix, all was written.
        const uint8_t zero[8] = {};
        if (align && n >= 0) c.ee_write(align, zero);
        reply(n);
        return;
    }
    case 0x03: {  // write: {int fd; void* buf; int size; int head; u8 head_data[16]}
        if (c.send.size() < 16) { reply(kEinval); return; }
        const auto it = files_.find(static_cast<int32_t>(c.arg(0)));
        const uint32_t size = c.arg(8);
        if (it == files_.end() || it->second.kind != Open::kTty || !it->second.writable) { reply(kEbadf); return; }
        if (size > INT32_MAX) { reply(kEinval); return; }
        const uint32_t head = c.arg(0xC);
        if (head > 16 || head > size || head > c.send.size() - 16) { reply(kEinval); return; }
        if (!size) { reply(0); return; }
        const uint32_t address = c.arg(4);
        const uint32_t tail = size - head;
        if (tail && (!ee_buffer(address, size))) { reply(kEfault); return; }
        // Bound the console message per RPC while reporting the complete write to the EE.
        constexpr uint32_t kMaxLog = 4096;
        std::string text(reinterpret_cast<const char*>(c.send.data() + 16), head);
        if (tail) text.append(reinterpret_cast<const char*>(iop_.ee_ptr(address + head, tail)), std::min(tail, kMaxLog - head));
        while (!text.empty() && (text.back() == '\r' || text.back() == '\n' || text.back() == '\0')) text.pop_back();
        if (!text.empty()) rt::log("tty: %s%s", text.c_str(), size > kMaxLog ? " [truncated]" : "");
        reply(static_cast<int32_t>(size));
        return;
    }
    case 0x04:  // lseek: {int fd; int offset; int whence}
        reply(c.send.size() >= 12 ? lseek(static_cast<int32_t>(c.arg(0)), static_cast<int32_t>(c.arg(4)), c.arg(8)) : kEinval);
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
    uint8_t block[kCompletionSize] = {};
    wr32(block + 0x00, c.arg(0));  // the semaphore
    wr32(block + 0x04, c.fn);
    wr32(block + 0x08, c.arg(4));  // where the result goes
    wr32(block + 0x0C, 4);
    wr32(block + 0x10, static_cast<uint32_t>(result));
    c.ret(0, 1);  // accepted
    // Delivered before the RPC's end (queued first): the EE's waits find the semaphore already signalled.
    // Reads must make their data visible before this completion wakes the EE's waiting thread.
    auto writes = std::move(c.ee_writes);
    c.ee_writes.clear();
    writes.emplace_back(completion_area_, std::vector<uint8_t>(block, block + sizeof block));
    // (A read's sectors, read on the host thread, are among those writes: the completion waits for them.)
    iop_.send_command(0x80000011, {}, 0, std::move(writes), c.delay, std::move(c.task));
    c.task = nullptr;
}

void FileIo::new_protocol(RpcCall& c) {
    if (c.recv.size() < 4) return;
    if (c.fn != 0xFF &&
        (c.send.size() < 0x10 || !completion_area_ || c.arg(8) != 4 || !ee_buffer(c.arg(4), 4) ||
         Iop::ee_overlap(c.arg(4), 4, completion_area_, kCompletionSize))) {
        c.ret(0, 0);  // rejected before the operation, so the EE does not wait for a completion
        return;
    }
    switch (c.fn) {
    case 0xFF:  // init {EE completion area, its second block}: the server's version tag ("3000"), then a mode word
        if (c.recv.size() < 8 || c.send.size() < 4 || !ee_buffer(c.arg(0), kCompletionSize)) {
            c.ret(0, 0);
            return;
        }
        completion_area_ = c.arg(0);
        std::memcpy(c.recv.data(), "3000", 4);
        c.ret(4, 0);  // mode 0: one completion block (2 would index them by the packet's word 3)
        return;
    case 0x00: {  // open {sema, result, 4, mode, ?, name[1024] @0x14, EE file slot @0x414}
        const uint32_t mode = c.arg(0xC);
        complete(c, (mode & 0x8000) || !has_path(c, 0x14) ? kEinval : open(c.str(0x14, 1024), mode));
        return;
    }
    case 0x01:  // close {sema, result, 4, fd, slot}
        complete(c, close(static_cast<int32_t>(c.arg(0xC))));
        return;
    case 0x02: {  // read {sema, result, 4, fd, EE buffer, size, -, slot}
        if (c.send.size() < 0x18) { complete(c, kEinval); return; }
        const auto it = files_.find(static_cast<int32_t>(c.arg(0xC)));
        if (it == files_.end()) { complete(c, kEbadf); return; }
        const uint32_t size = c.arg(0x14);
        const int32_t n = read(it->second, c.arg(0x10), size, c, 0, c.arg(4));
        complete(c, n);
        return;
    }
    case 0x04:  // lseek {sema, result, 4, fd, offset, whence, slot}
        complete(c, c.send.size() >= 0x18 ? lseek(static_cast<int32_t>(c.arg(0xC)), static_cast<int32_t>(c.arg(0x10)), c.arg(0x14))
                                         : kEinval);
        return;
    default: rt::fatal("IOP: fileio (libkernl 3000 protocol) function 0x%x is not implemented", c.fn);
    }
}

}  // namespace tokyobus::iop
