// The disc drive, as the IOP's cdvdman/cdvdfsv serve it to libcdvd's sceCd* (RPC servers 0x80000592-0x8000059C),
// and the disc image itself: an ISO 9660 image read 2048-byte sector by sector, with the file lookup sceCdSearchFile,
// fileio's cdrom0: and the sound part's streaming need (Disc::find, Disc::read).
//
// Runtime code: no std::format here.
#pragma once

#include <array>
#include <atomic>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <map>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "iso9660.hpp"
#include "qilin/disc_sectors.hpp"

namespace tokyobus::iop {

class Iop;
struct RpcCall;

inline constexpr uint32_t kSectorSize = 2048;

struct DiscFile {
    uint32_t lsn = 0;
    uint32_t size = 0;
    bool directory = false;
    std::string name;               // as on the disc, without its version
    std::array<uint8_t, 7> iso_date{};  // the directory record's date: years since 1900, month, day, h, m, s, GMT offset
    uint32_t version = 0;
};

class Disc {
public:
    // Opens an ISO 9660 image (false: no file, or no primary volume descriptor).
    bool open(const std::filesystem::path& path);
    // (A flag of its own: the guest's thread asks while the host thread reads the file, and the stream isn't to be
    // asked from two threads at once.)
    bool is_open() const { return open_.load(std::memory_order_acquire); }
    uint32_t sectors() const { return sectors_; }
    // `count` sectors from `lsn` into `out` (count * 2048 bytes); fatal past the end of the image. try_read may be
    // called from the IOP's host thread while the guest's thread looks files up (the image's reads are locked). One that
    // fails is tried again on the image opened anew, and waits for the player (disc_wait.hpp): false past the end at once,
    // else only where nobody can be asked.
    void read(uint32_t lsn, uint32_t count, uint8_t* out);
    bool try_read(uint32_t lsn, uint32_t count, uint8_t* out);
    // "\SOUND\BGM\A.INF;1", "cdrom0:\MODULES\X.IRX", "/a/b": case-insensitive, ";1" optional.
    std::optional<DiscFile> find(std::string_view path);
    // A directory's entries (without "." and ".."), read once and kept: the reference stays valid until open(). Empty
    // for a file or a directory record that doesn't read (not kept: such a record is the caller's mistake).
    const std::vector<DiscFile>& list(const DiscFile& directory);

private:
    struct Image {
        std::ifstream file;
        qilin::disc_sectors::Layout layout;
        uint32_t sectors = 0;
        iso9660::Sector volume{};  // the primary volume descriptor: the disc's name and dates
        DiscFile root;
    };
    static std::optional<Image> load(const std::filesystem::path& path);
    bool read_piece(uint32_t lsn, uint32_t count, uint8_t* out);  // (under io_)
    bool reopen();  // the same disc's image opened anew, under io_; false: not there, or another disc

    std::mutex io_;  // file_'s reads
    std::ifstream file_;
    std::filesystem::path path_;
    iso9660::Sector volume_{};
    std::atomic<bool> open_{false};  // file_ open and the image read (set last by open())
    qilin::disc_sectors::Layout layout_;
    uint32_t sectors_ = 0;
    DiscFile root_;
    std::map<std::pair<uint32_t, uint32_t>, std::vector<DiscFile>> dirs_;  // by directory extent
};

class Cdvd {
public:
    explicit Cdvd(Iop& iop);
    void install();  // cdvdfsv's servers (they are in the IOP's ROM: at boot and after every reboot)
    Disc& disc();    // opened on first use (fatal without a disc image, or with one that isn't ISO 9660)
    // `count` sectors from `lsn` of the game's disc: fatal past the image's end or if the image can't be read.
    void read_sectors(uint32_t lsn, uint32_t count, uint8_t* out);
    // EE cycles a read of `bytes` takes at the drive's speed (0 with instant_cd).
    uint64_t read_cycles(uint64_t bytes);
    // `n` bytes from byte `skip` of `count` sectors at `lsn`, read on the IOP's host thread into the answer's EE
    // memory at `address` (IOP memory with `to_iop`): fatal at once past the image's end, at delivery if the image
    // can't be read and nobody can be asked (RpcCall::ee_write_host).
    void read_for(RpcCall& c, bool to_iop, uint32_t address, uint32_t lsn, uint32_t count, uint32_t skip, uint32_t n);

private:
    void ncmd(RpcCall& c);
    void scmd(RpcCall& c);
    void search_file(RpcCall& c);

    Iop& iop_;
    Disc disc_;
    uint32_t error_ = 0;
    uint32_t drive_status_ = 0;
};

}  // namespace tokyobus::iop
