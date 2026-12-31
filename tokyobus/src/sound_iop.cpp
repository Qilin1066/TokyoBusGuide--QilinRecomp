// The sound modules on part G's IOP (sound_iop.hpp).
#include "sound_iop.hpp"

#include <cstring>
#include <mutex>
#include <algorithm>
#include <utility>

#include "cdvd.hpp"
#include "disc_wait.hpp"
#include "qilin/path.hpp"
#include "qilin/rt/report.hpp"
#include "sound_pcm.hpp"
#include "sound_snd2.hpp"
#include "sound_ssd.hpp"
#include "sound_stm.hpp"

namespace tokyobus::sound {

namespace {

// The disc image again, read on its own (the worker's reads never wait for, or move, the EE's).
class IsoDisc final : public SoundDisc {
public:
    explicit IsoDisc(const std::filesystem::path& image) : image_(image) {}
    bool find(const std::string& path, uint32_t& lba, uint32_t& size) override {
        std::lock_guard g(m_);
        open();
        const auto f = disc_.find(path);
        if (!f || f->directory) return false;
        lba = f->lsn, size = f->size;
        return true;
    }
    bool read(uint32_t lba, uint64_t offset, std::span<uint8_t> bytes) override {
        if (bytes.empty()) return true;
        // The lock only to open the image: the reads are the Disc's own to order (in pieces, Disc::try_read). Held
        // across the read, it kept a LIBSTM, LIBPCM or SSD open on the guest's thread (a file looked up, under the sound
        // lock that the mixer needs for every block) waiting for the whole of another thread's read: LIBSTM's scatter
        // reads on the IOP's host thread, up to 610 ms on a cold image, or a bank on the worker.
        {
            std::lock_guard g(m_);
            open();
        }
        // The sectors the bytes lie in, read in one go (a 128 KiB BGM chunk was 64 reads of one sector each), and a
        // read error or a range past the image answered false, as SoundDisc says (it ended the program instead,
        // where LIBSND2's bank load reports the error to the game).
        const uint64_t first = uint64_t{lba} + offset / iop::kSectorSize;
        const uint64_t in = offset % iop::kSectorSize;
        const uint64_t count = (in + bytes.size() + iop::kSectorSize - 1) / iop::kSectorSize;
        if (first + count > disc_.sectors()) return false;
        uint8_t sector[iop::kSectorSize];
        uint64_t lsn = first;
        size_t done = 0;
        if (in) {  // the head, inside the first sector
            if (!disc_.try_read(static_cast<uint32_t>(lsn++), 1, sector)) return false;
            done = static_cast<size_t>(std::min<uint64_t>(iop::kSectorSize - in, bytes.size()));
            std::memcpy(bytes.data(), sector + in, done);
        }
        if (const size_t whole = (bytes.size() - done) / iop::kSectorSize) {  // whole sectors, straight in
            if (!disc_.try_read(static_cast<uint32_t>(lsn), static_cast<uint32_t>(whole), bytes.data() + done)) return false;
            lsn += whole;
            done += whole * iop::kSectorSize;
        }
        if (done < bytes.size()) {  // the tail
            if (!disc_.try_read(static_cast<uint32_t>(lsn), 1, sector)) return false;
            std::memcpy(bytes.data() + done, sector, bytes.size() - done);
        }
        return true;
    }

private:
    void open() {
        if (!disc_.is_open() && !disc_wait().read([&] { return disc_.open(image_); }))
            qilin::rt::fatal("sound: cannot open the disc image %s", qilin::utf8_path(image_).c_str());
    }
    std::filesystem::path image_;
    std::mutex m_;
    iop::Disc disc_;
};

// The RPC call the guest's thread is in (null elsewhere: the mixer's timers).
thread_local iop::RpcCall* t_call = nullptr;

class IopSide final : public SoundIop {
public:
    explicit IopSide(iop::Iop& iop) : iop_(iop) {}
    // Called from the mixer thread's timers too: EE writes are queued and land at the IOP's next poll (as SIF0's
    // DMA lands between the EE's instructions); IOP memory is read and written under the lock sif_set_dma takes.
    // Inside an RPC call that has handed the host thread a read (ee_write_read), with the answer after that read.
    void ee_write(uint32_t ee, std::span<const uint8_t> b) override {
        if (t_call && t_call->task) t_call->ee_write(ee, b);
        else iop_.ee_write_async(ee, b);
    }
    void ee_write_read(uint32_t ee, uint32_t size, std::function<bool(std::span<uint8_t>)> read,
                       const std::string& failure) override {
        if (!t_call) return SoundIop::ee_write_read(ee, size, std::move(read), failure);
        t_call->ee_write_host(ee, size, std::move(read), failure);
    }
    void host_then(std::span<uint8_t> receive, std::function<bool()> work,
                   std::function<void(std::span<uint8_t> answer, bool ok)> after) override {
        if (!t_call) return SoundIop::host_then(receive, std::move(work), std::move(after));
        t_call->host_then([job = std::move(work)](iop::HostTask&) { return job(); }, std::move(after));
    }
    void iop_read(uint32_t a, std::span<uint8_t> b) override { iop_.iop_read_async(a, b); }
    void iop_write(uint32_t a, std::span<const uint8_t> b) override { iop_.iop_write_async(a, b); }
    uint32_t iop_alloc(uint32_t bytes) override { return iop_.heap_alloc(bytes); }
    void iop_free(uint32_t a) override { iop_.heap_free(a); }

private:
    iop::Iop& iop_;
};

}  // namespace

struct SoundModules::Impl {
    explicit Impl(iop::Iop& i) : iop(i), disc(i.config().disc), side(i), system(disc) { system.set_iop(&side); }
    // The stream worker's jobs (bank loads, read-ahead) run on the servers: they finish before the servers go.
    // So do the IOP's host thread's reads of this disc (LIBSTM's).
    ~Impl() {
        iop.wait_host_idle();
        system.stop_worker();
    }
    Impl(const Impl&) = delete;
    Impl& operator=(const Impl&) = delete;
    iop::Iop& iop;
    IsoDisc disc;
    IopSide side;
    SoundSystem system;
    std::unique_ptr<SsdServer> ssd;
    std::unique_ptr<StmServer> stm;
    std::unique_ptr<PcmServer> pcm;
    std::unique_ptr<Snd2Server> snd2;
    size_t exported = 0;  // servers already handed to the IOP

    // The servers a module's start registered with the sound system become IOP servers.
    void export_servers() {
        const auto& servers = system.servers();
        for (; exported < servers.size(); ++exported) {
            const SoundRpcServer s = servers[exported];
            iop::IopServer server;
            server.id = s.id;
            server.module = s.name;
            server.handler = [this, id = s.id](iop::RpcCall& c) {
                t_call = &c;
                system.call(id, c.fn, c.send, c.recv);
                t_call = nullptr;
            };
            iop.add_server(std::move(server));
        }
    }
};

SoundModules::SoundModules(iop::Iop& iop) : impl_(std::make_unique<Impl>(iop)), system_(&impl_->system) {}
SoundModules::~SoundModules() = default;

void SoundModules::install() {
    Impl& m = *impl_;
    // Libraries with no server of their own: their work is done by the servers that use them.
    static constexpr std::pair<const char*, const char*> kLibraries[] = {
        {"LIBSD", "Sound_Device_Library"}, {"MODHSYN", "SPU2_Synthesizer_Module"}, {"MODMIDI", "Midi_Sequencer_Module"},
        {"MODMSIN", "Midi_Message_Input_Module"}, {"MODSEIN", "SE_Sequence_Input_Module"},
        {"MODSESQ", "SE_Sequencer_Module"}, {"SDHD", "Sound_Data_HD"}};
    for (const auto& [name, iopmod] : kLibraries) m.iop.register_module(name, iopmod, nullptr);
    m.iop.register_module("SSD", "ssd", [&m](iop::Iop&, std::string_view) {
        if (!m.ssd) m.ssd = std::make_unique<SsdServer>(m.system), m.ssd->start();
        m.export_servers();
    });
    m.iop.register_module("LIBSTM", "libstm", [&m](iop::Iop&, std::string_view) {
        if (!m.stm) m.stm = std::make_unique<StmServer>(m.system), m.stm->start();
        m.export_servers();
    });
    m.iop.register_module("LIBPCM", "PCM Stream_Driver", [&m](iop::Iop&, std::string_view) {
        if (!m.pcm) m.pcm = std::make_unique<PcmServer>(m.system), m.pcm->start();
        m.export_servers();
    });
    m.iop.register_module("LIBSND2", "Sound_Driver_2", [&m](iop::Iop&, std::string_view) {
        if (!m.snd2) m.snd2 = std::make_unique<Snd2Server>(m.system, m.pcm.get()), m.snd2->start();
        m.export_servers();
    });
}

}  // namespace tokyobus::sound
