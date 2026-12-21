// The sound modules on part G's IOP (sound_iop.hpp).
#include "sound_iop.hpp"

#include <cstring>
#include <mutex>
#include <utility>

#include "cdvd.hpp"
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
        std::lock_guard g(m_);
        open();
        uint64_t done = 0;
        uint8_t sector[iop::kSectorSize];
        while (done < bytes.size()) {
            const uint64_t at = offset + done;
            const auto lsn = static_cast<uint32_t>(lba + at / iop::kSectorSize);
            if (lsn >= disc_.sectors()) return false;
            disc_.read(lsn, 1, sector);
            const uint64_t in = at % iop::kSectorSize;
            const uint64_t n = std::min<uint64_t>(iop::kSectorSize - in, bytes.size() - done);
            std::memcpy(bytes.data() + done, sector + in, n);
            done += n;
        }
        return true;
    }

private:
    void open() {
        if (!disc_.is_open() && !disc_.open(image_))
            qilin::rt::fatal("sound: cannot open the disc image %s", qilin::utf8_path(image_).c_str());
    }
    std::filesystem::path image_;
    std::mutex m_;
    iop::Disc disc_;
};

class IopSide final : public SoundIop {
public:
    explicit IopSide(iop::Iop& iop) : iop_(iop) {}
    // Called from the mixer thread's timers too: EE writes are queued and land at the IOP's next poll (as SIF0's
    // DMA lands between the EE's instructions); IOP memory is read and written under the lock sif_set_dma takes.
    void ee_write(uint32_t ee, std::span<const uint8_t> b) override { iop_.ee_write_async(ee, b); }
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
    ~Impl() { system.stop_worker(); }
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
            server.handler = [this, id = s.id](iop::RpcCall& c) { system.call(id, c.fn, c.send, c.recv); };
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
