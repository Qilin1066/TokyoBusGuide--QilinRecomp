// The memory cards: mcman/mcserv (RPC 0x80000400) as libmc calls it, and mcxserv (0x80000420, the PocketStation
// library tbg1 links) answering that there is no PocketStation.
//
// A card is a folder in the save folder (Config::memory_cards / "card0" for port 1, the only card inserted): a
// directory on the card is a folder, a file a file, so saves can be copied and backed up by hand. The card's 8 MiB
// are counted the way the console counts them (1 KiB clusters, two 512-byte entries per cluster) for the free space.
// Times come from the host files' modification times. Before the first change to the card in a run the program is
// told (set_before_change: the saves' history, save_history.hpp, keeps a copy of the card then).
// A file being written is never changed in place: the first write through a handle (or an open that creates over an
// existing file, which empties it) works on a copy beside the card (Config::memory_cards / ".qilin-mc-pending-*"),
// flushed and renamed over the file when the game closes the handle or flushes it (sceMcClose, sceMcFlush). A crash,
// a full disk or the window closed in the middle of a save leaves the previous save whole; the game's own reads
// through any handle see the copy meanwhile. Every mcserv call is served on the IOP's host thread (serve), in order,
// its answer delivered when it is done: the host's disk never holds up the guest.
//
// A file of the card another program holds (a virus scanner, a cloud folder's upload) is waited for, two seconds at most.
// Still held, the game is told "denied", never that there is no such file, and nothing goes over that file, deletes or
// renames it in this run until the game has read it (keep_unread): a game that answers an unreadable save by making a new
// one would otherwise put it over the player's.
//
// Runtime code: no std::format here.
#pragma once

#include <array>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <functional>
#include <map>
#include <set>
#include <span>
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
    ~MemoryCards();  // writes not yet closed are dropped: the files keep their last complete contents
    MemoryCards(const MemoryCards&) = delete;
    MemoryCards& operator=(const MemoryCards&) = delete;
    void install_mcserv();
    void install_mcxserv();
    void reset();
    std::filesystem::path card_folder(unsigned port) const;
    bool inserted(unsigned port, unsigned slot = 0) const { return port == 0 && slot == 0; }
    uint32_t free_clusters(unsigned port) const;
    // Called once a run, before the first change to the card (a folder or file made, written, renamed or deleted, the
    // card formatted). False: the change is refused (the game is told kMcDenied) and it is asked again at the next.
    void set_before_change(std::function<bool()> before) { before_change_ = std::move(before); }

    // Told, on the IOP's host thread, what the player should know: a save on the card that can't be read, a save refused.
    void set_tell_player(std::function<void(const std::string&)> tell) { tell_player_ = std::move(tell); }

    static constexpr uint32_t kTotalClusters = 8000;  // what an empty 8 MiB card reports free

private:
    struct Handle {
        unsigned port = 0;
        std::filesystem::path host;
        uint32_t flags = 0;
        uint32_t pos = 0;
        bool directory = false;
        std::filesystem::path pending;  // the copy this handle's writes go to until it is closed (empty: none)
    };
    struct Entry {  // one sceMcTblGetDir
        std::string name;
        bool directory = false;
        uint32_t size = 0;
        std::filesystem::file_time_type time;
    };

    // The guest's call, handed whole to the IOP's host thread (the card's state is only that thread's while it runs):
    // its answer waits for it, the guest runs on (a save's copy, writes and flushes took up to 130 ms of it).
    void serve(RpcCall& c);
    // One call, on the host thread. `ee_input`: the EE memory it reads, taken when it was made (sceMcWrite's data,
    // sceMcSetFileInfo's entry).
    void mcserv(RpcCall& c, std::span<const uint8_t> ee_input);
    // "/A/b" (absolute) or relative to the port's current directory -> the card path, normalised ("/A/b"); false
    // if it climbs above the root.
    bool resolve(unsigned port, const std::string& name, std::string& out) const;
    std::filesystem::path host_of(unsigned port, const std::string& card_path) const;
    int32_t open(unsigned port, unsigned slot, const std::string& name, uint32_t flags);
    int32_t get_dir(RpcCall& c);
    std::vector<uint8_t> table_entry(const Entry& e) const;
    bool changing();
    void read_failed(const std::filesystem::path& host);  // the game couldn't read it: kept from changes, the player told
    // A change to `host` (or, a folder, to what is in it) refused: a file there couldn't be read yet. The player is told.
    bool keep_unread(const std::filesystem::path& host);
    void tell_player(const std::string& text) const;
    // The handle's file on the card now (empty if the path no longer leads to it), and what its reads see: the
    // pending copy of a handle writing it, else the file.
    std::filesystem::path backing(const Handle& h) const;
    std::filesystem::path content(const Handle& h) const;
    bool stage(Handle& h, bool empty);  // the pending copy made (of the file, or empty)
    bool commit(Handle& h);             // the pending copy flushed and renamed over the file
    void discard(Handle& h);            // the pending copy dropped
    uint64_t pending_clusters(unsigned port, const Handle* except) const;  // what other pending copies grow by
    void drop_stale_pending() const;    // copies left by a run that ended in the middle of a save

    std::function<bool()> before_change_;
    std::function<void(const std::string&)> tell_player_;
    std::set<std::filesystem::path> unread_;  // this run: files the game couldn't read, and hasn't since
    bool changed_ = false;  // this run: the card changed (before_change_ said yes)

    Iop& iop_;
    std::map<int32_t, Handle> handles_;
    std::array<std::string, 2> cwd_{"/", "/"};
    std::array<bool, 2> reported_{};  // GetInfo said "new card" once
    bool dir_search_ = false;
    std::vector<Entry> dir_rest_;     // sceMcGetDir's entries not yet returned (mode 1 continues)
    uint32_t pending_serial_ = 0;
};

}  // namespace tokyobus::iop
