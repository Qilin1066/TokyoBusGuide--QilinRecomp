// The memory cards: mcman/mcserv (RPC 0x80000400) as libmc calls it, and mcxserv (0x80000420, the PocketStation
// library tbg1 links) answering that there is no PocketStation.
//
// A card is a folder in the save folder (Config::memory_cards / "card0" for port 1, the only card inserted): a
// directory on the card is a folder, a file a file, so saves can be copied and backed up by hand. The card's 8 MiB
// are counted the way the console counts them (1 KiB clusters, two 512-byte entries per cluster) for the free space.
// Times come from the host files' modification times. Before the first change to the card in a run the program is
// told (set_before_change: the saves' history, save_history.hpp, keeps a copy of the card then).
//
// Runtime code: no std::format here.
#pragma once

#include <array>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <functional>
#include <map>
#include <string>
#include <vector>

namespace tokyobus::iop {

class Iop;
struct RpcCall;

// libmc's results.
inline constexpr int32_t kMcOk = 0, kMcChangedCard = -1, kMcFull = -3, kMcNoEntry = -4, kMcDenied = -5,
                         kMcNotEmpty = -6, kMcUpLimitHandle = -7, kMcNoCard = -10;

class MemoryCards {
public:
    explicit MemoryCards(Iop& iop);
    void install_mcserv();
    void install_mcxserv();
    void reset();
    std::filesystem::path card_folder(unsigned port) const;
    bool inserted(unsigned port, unsigned slot = 0) const { return port == 0 && slot == 0; }
    uint32_t free_clusters(unsigned port) const;
    // Called once a run, before the first change to the card (a folder or file made, written, renamed or deleted, the
    // card formatted). False: the change is refused (the game is told kMcDenied) and it is asked again at the next.
    void set_before_change(std::function<bool()> before) { before_change_ = std::move(before); }

    static constexpr uint32_t kTotalClusters = 8000;  // what an empty 8 MiB card reports free

private:
    struct Handle {
        unsigned port = 0;
        std::filesystem::path host;
        uint32_t flags = 0;
        uint32_t pos = 0;
        bool directory = false;
    };
    struct Entry {  // one sceMcTblGetDir
        std::string name;
        bool directory = false;
        uint32_t size = 0;
        std::filesystem::file_time_type time;
    };

    void mcserv(RpcCall& c);
    // "/A/b" (absolute) or relative to the port's current directory -> the card path, normalised ("/A/b"); false
    // if it climbs above the root.
    bool resolve(unsigned port, const std::string& name, std::string& out) const;
    std::filesystem::path host_of(unsigned port, const std::string& card_path) const;
    int32_t open(unsigned port, unsigned slot, const std::string& name, uint32_t flags);
    int32_t get_dir(RpcCall& c);
    std::vector<uint8_t> table_entry(const Entry& e) const;
    bool changing();

    std::function<bool()> before_change_;
    bool changed_ = false;  // this run: the card changed (before_change_ said yes)

    Iop& iop_;
    std::map<int32_t, Handle> handles_;
    std::array<std::string, 2> cwd_{"/", "/"};
    std::array<bool, 2> reported_{};  // GetInfo said "new card" once
    bool dir_search_ = false;
    std::vector<Entry> dir_rest_;     // sceMcGetDir's entries not yet returned (mode 1 continues)
};

}  // namespace tokyobus::iop
