// The sound modules on part G's IOP (iop.hpp): registers LIBSD, the MOD* synth libraries, SDHD, SSD, LIBSTM, LIBPCM
// and LIBSND2 as known modules whose start brings up the native server, wraps each SoundRpcServer as an IopServer,
// and gives the modules the IOP side they need (SoundIop: IOP memory, the IOP heap, SIF DMA to the EE) and the disc
// (SoundDisc: a reader of its own on the same image, so the stream worker never shares a file with the EE's cdvd).
//
// Threads: the modules' 240 Hz/60 Hz timers run on the mixer's thread and write their status blocks into EE memory
// and read LIBSND2's command buffer from IOP memory directly, while the guest runs, as the IOP's DMA does on the
// console (the EE reads those blocks uncached and handshakes by serial numbers). docs/sound.md, "Interfaces".
#pragma once

#include <memory>

#include "iop.hpp"
#include "sound_system.hpp"

namespace tokyobus::sound {

class SoundModules {
public:
    // Builds the sound system on the IOP's disc image; call install() once, before the game loads modules.
    explicit SoundModules(iop::Iop& iop);
    ~SoundModules();
    void install();
    SoundSystem& system() { return *system_; }  // the mixer's (sound_output.hpp) source

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
    SoundSystem* system_ = nullptr;
};

}  // namespace tokyobus::sound
