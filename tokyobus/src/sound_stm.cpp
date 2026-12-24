// LIBSTM natively (sound_stm.hpp).
#include "sound_stm.hpp"

#include <algorithm>
#include <cstdio>
#include <vector>

#include "qilin/rt/report.hpp"

namespace tokyobus::sound {

namespace {
constexpr int32_t kBadHandle = -0x1f2, kOpenFailed = -0x1f0;
}

void StmServer::start() {
    sys_.register_server({kLibStmRpcId, "LIBSTM", [this](uint32_t fn, std::span<const uint8_t> s, std::span<uint8_t> r) { call(fn, s, r); }});
}

const StmServer::Stream* StmServer::stream(uint32_t handle) const {
    const Stream& s = streams_[handle & 15];
    return s.handle && s.handle == handle ? &s : nullptr;
}

StmServer::Stream* StmServer::find(uint32_t handle) {
    Stream& s = streams_[handle & 15];
    return s.handle && s.handle == handle ? &s : nullptr;
}

void StmServer::write_status(const Stream& s, bool open) {
    if (!status_ee_) return;
    std::array<uint8_t, 64> rec{};
    if (open) {
        wr32(rec, 0x00, s.handle);
        wr32(rec, 0x04, s.size);
        wr32(rec, 0x08, static_cast<uint32_t>(s.pos));
        wr32(rec, 0x14, s.request);
    }
    sys_.iop().ee_write(status_ee_ + 0x40 + (s.handle & 15) * 64, rec);
}

int32_t StmServer::open(uint32_t hint, const std::string& name, uint32_t lba, uint32_t size) {
    if (!name.empty()) {
        if (name.rfind("cdrom", 0) != 0 && name.find(':') != std::string::npos)
            qilin::rt::fatal("LIBSTM: opening \"%s\": only the disc (cdrom0:) is served", name.c_str());
        if (!sys_.disc().find(disc_path(name), lba, size)) return kOpenFailed;
    }
    Stream* s = find(hint);
    if (!s) {
        auto it = std::ranges::find_if(streams_, [](const Stream& x) { return x.handle == 0; });
        if (it == streams_.end()) return -0x1ee;  // busy: every slot in use
        s = &*it;
        const auto slot = static_cast<uint32_t>(it - streams_.begin());
        s->handle = (sequence_ << 4) | slot;
        sequence_ = sequence_ == 0xffffff ? 1 : sequence_ + 1;
    }
    s->lba = lba, s->size = size, s->pos = 0, s->request = 0;
    write_status(*s, true);
    return static_cast<int32_t>(s->handle);
}

int32_t StmServer::read_to_ee(std::unique_lock<std::mutex>& lock, Stream& s, uint32_t ee, uint32_t size) {
    const uint64_t left = s.pos < s.size ? s.size - s.pos : 0;
    const auto n = static_cast<uint32_t>(std::min<uint64_t>(size, left));
    if (n) {
        // Read on part G's host thread, without holding up the guest (a scatter read of a cold disc took up to 230 ms
        // here, every vertical blank late meanwhile): the answer, and the status after it, wait for the bytes. Never
        // under the sound lock either (the mixer takes it for each block; a SoundIop that reads at once reads here).
        SoundDisc& disc = sys_.disc();
        const uint32_t lba = s.lba;
        const uint64_t pos = s.pos;
        char failure[96];
        std::snprintf(failure, sizeof failure, "LIBSTM: reading %u bytes at %llu of LBA %u failed", n,
                      static_cast<unsigned long long>(pos), lba);
        lock.unlock();
        sys_.iop().ee_write_read(ee, n, [&disc, lba, pos](std::span<uint8_t> out) { return disc.read(lba, pos, out); },
                                 failure);
        lock.lock();
        s.pos += n;
    }
    return static_cast<int32_t>(n);
}

void StmServer::call(uint32_t fn, std::span<const uint8_t> send, std::span<uint8_t> receive) {
    auto arg = [&](size_t i) { return rd32(send, 4 * i); };
    auto ret = [&](int32_t v) { wr32(receive, 0, static_cast<uint32_t>(v)); };
    std::unique_lock g(sys_.lock());
    const uint32_t cmd = fn & ~0xfu;
    switch (cmd) {
    case 0x10: status_ee_ = arg(0); return ret(0);
    case 0x20: {  // allocate (the game's IOP heap)
        const uint32_t a = sys_.iop().iop_alloc(arg(0));
        return ret(static_cast<int32_t>(a));
    }
    case 0x30: {  // close a stream, or free a heap block
        if (Stream* s = find(arg(0))) {
            write_status(*s, false);
            *s = Stream{};
        } else {
            sys_.iop().iop_free(arg(0));
        }
        return ret(0);
    }
    case 0x40: return ret(open(arg(0), rd_string(send, 8), 0, 0));
    case 0x50: return ret(open(arg(0), {}, arg(1), arg(2)));
    case 0x60: {
        Stream* s = find(arg(0));
        if (!s) return ret(kBadHandle);
        const int64_t off = static_cast<int32_t>(arg(1));
        const int64_t base = arg(2) == 0 ? 0 : arg(2) == 1 ? int64_t(s->pos) : int64_t(s->size);
        s->pos = static_cast<uint64_t>(std::clamp<int64_t>(base + off, 0, s->size));
        return ret(static_cast<int32_t>(s->pos));
    }
    case 0x70:
    case 0x100: {
        Stream* s = find(arg(0));
        if (!s) return ret(kBadHandle);
        if (cmd == 0x100) {
            const int64_t off = static_cast<int32_t>(arg(6));
            const int64_t base = arg(7) == 0 ? 0 : arg(7) == 1 ? int64_t(s->pos) : int64_t(s->size);
            s->pos = static_cast<uint64_t>(std::clamp<int64_t>(base + off, 0, s->size));
        }
        const int32_t n = read_to_ee(g, *s, arg(1), arg(2));
        s->request = arg(5);
        write_status(*s, true);
        std::fill(receive.begin(), receive.end(), uint8_t{0});
        return ret(n);  // no fix-ups: the data is where it was asked for
    }
    case 0x80: {
        Stream* s = find(arg(0));
        return ret(s ? static_cast<int32_t>(s->pos) : kBadHandle);
    }
    case 0xa0:
    case 0xf0: return ret(find(arg(0)) ? 0 : kBadHandle);  // nothing pending: reads are done at once
    case 0xd0: {
        Stream* s = find(arg(0));
        if (!s) return ret(kBadHandle);
        const uint32_t count = arg(2);
        // (send.size() - 0x10 would wrap below 16 bytes and let any count through: billions of empty reads)
        if (send.size() < 0x10 || count > (send.size() - 0x10) / 16) qilin::rt::fatal("LIBSTM: a scatter read of %u entries in %zu bytes", count, send.size());
        for (uint32_t i = 0; i < count; ++i) {
            // {EE buffer, size, file offset (0xffffffff: where the last one ended)}: the EE (0x1bc258, mode 1) sorts
            // the entries by offset and checks all three are 64-byte aligned.
            const uint32_t ee = arg(4 + 4 * i), size = arg(5 + 4 * i), offset = arg(6 + 4 * i);
            if (offset != 0xffffffffu) s->pos = std::min<uint64_t>(offset, s->size);
            read_to_ee(g, *s, ee, size);
        }
        s->request = arg(1);
        write_status(*s, true);
        std::fill(receive.begin(), receive.end(), uint8_t{0});
        return;
    }
    case 0xe0: {
        Stream* s = find(arg(0));
        if (!s) return ret(kBadHandle);
        s->param = arg(1);
        return ret(0);
    }
    default: qilin::rt::fatal("LIBSTM: RPC function 0x%x is not implemented (docs/sound.md)", fn);
    }
}

}  // namespace tokyobus::sound
