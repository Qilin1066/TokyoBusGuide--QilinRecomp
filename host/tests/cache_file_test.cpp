#include "qilin/host/cache_file.hpp"

#include <cstdio>
#include <fstream>
#include <string>
#include <chrono>
#include <iterator>
#include <thread>
#ifdef _WIN32
#include <process.h>
#else
#include <unistd.h>
#endif

namespace {
int failures = 0;
void check(bool ok, const char* message) {
    if (!ok) { std::fprintf(stderr, "FAIL: %s\n", message); ++failures; }
}
std::string read(const std::filesystem::path& path) {
    std::ifstream input(path, std::ios::binary);
    return {std::istreambuf_iterator<char>(input), std::istreambuf_iterator<char>()};
}
}

int main() {
    namespace fs = std::filesystem;
    namespace cache = qilin::host::cache_file;
    const auto root = fs::temp_directory_path() /
        ("qilin-cache-file-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    std::error_code ec;
    if (!fs::create_directory(root, ec)) return 1;
    const auto path = root / fs::path(u8"cache-\u00e9-\u4fdd\u5b58.bin"), blocked = root / "blocked";
    check(cache::write(path, "old") && cache::write(path, "new") && read(path) == "new", "replace a cache completely");
    check(cache::append(path, "tail") && read(path) == "newtail", "append a whole key batch");
    auto bad_name = path.native();
    bad_name.push_back(fs::path::value_type{});
    bad_name += fs::path("ignored").native();
    const fs::path bad_path(bad_name);
    check(!cache::write(bad_path, "bad") && read(path) == "newtail",
          "a cache destination with an embedded NUL does not replace the file before it");
    check(cache::write(path, "newtail"), "restore the fixture before checking append");
    check(!cache::append(bad_path, "bad") && read(path) == "newtail",
          "a journal path with an embedded NUL does not append to the file before it");
    check(cache::write(path, "newtail"), "restore the fixture after checking invalid paths");
    // (Copied from a disc or an archive, a file keeps its read-only mark.)
    fs::permissions(path, fs::perms::owner_write | fs::perms::group_write | fs::perms::others_write, fs::perm_options::remove, ec);
    check(cache::write(path, "newtail") && read(path) == "newtail", "a read-only cache is replaced");
    check(fs::create_directory(blocked), "create blocked destination");
    check(!cache::write(blocked, "bad") && !cache::append(blocked, "bad") && fs::is_directory(blocked),
          "failed writes preserve their destination");
    check(!cache::write(root / "missing" / "cache", "bad") && read(path) == "newtail", "missing parent does not alter another cache");
    check(fs::remove(blocked), "remove blocked destination");
    check(cache::append(blocked, "retry") && read(blocked) == "retry", "failed destinations can be retried");
    std::string journal(2 * 65536 + 31, '\0');
    for (size_t i = 0; i < journal.size(); ++i) journal[i] = static_cast<char>(i % 251);
    check(cache::write(path, journal) && cache::append(path, "batch") && read(path) == journal + "batch",
          "a journal spanning multiple blocks is copied without changing binary data");
    const std::string first(10000, 'a'), second(10000, 'b');
    bool first_ok = false, second_ok = false;
    std::thread a([&] { first_ok = cache::write(path, first); });
    std::thread b([&] { second_ok = cache::write(path, second); });
    a.join(); b.join();
    const auto result = read(path);
    check(first_ok && second_ok && (result == first || result == second), "concurrent replacements use separate temporaries");
    {
        auto parent = root;
#ifdef _WIN32
        const auto native = parent.native();
        if (!native.starts_with(L"\\\\?\\"))
            parent = native.starts_with(L"\\\\") ? L"\\\\?\\UNC\\" + native.substr(2) : L"\\\\?\\" + native;
#endif
        const auto long_name = parent / (std::string(250, 'w') + ".bin");
        check(cache::write(long_name, "start") && cache::append(long_name, "end") && read(long_name) == "startend", "long cache filename");
        fs::remove(long_name, ec);
    }
    {
        // What a process that ended in the middle of a write left behind goes at the next write; one
        // being written now by another copy stays.
        const auto old_one = root / ".qilin.tmp.cache.12.3", new_one = root / ".qilin.tmp.cache.45.6",
                   other = root / ".qilin.tmp.cache.notes.txt";
        std::ofstream(old_one) << "old";
        std::ofstream(new_one) << "new";
        std::ofstream(other) << "the player's";
        fs::last_write_time(old_one, fs::file_time_type::clock::now() - std::chrono::hours(1), ec);
        fs::last_write_time(other, fs::file_time_type::clock::now() - std::chrono::hours(1), ec);
        check(cache::write(path, "tidy") && !fs::exists(old_one) && fs::exists(new_one), "old temporaries are removed, new ones kept");
        check(fs::exists(other), "and a file only named alike is left alone");
        fs::remove(new_one, ec);
        fs::remove(other, ec);
    }
    {
        // The older versions' temporaries: gone with the next write once a day old and their program ended,
        // and nothing else. (4000000 and more: no program's number.)
#ifdef _WIN32
        const std::string own = std::to_string(_getpid());
#else
        const std::string own = std::to_string(getpid());
#endif
        const auto leave = [&](const std::string& name, int hours) {
            std::ofstream(root / name) << "left";
            fs::last_write_time(root / name, fs::file_time_type::clock::now() - std::chrono::hours(hours));
            return root / name;
        };
        const auto gone = leave("pipelines.bin.tmp.400000004.0", 25), gone_keys = leave("pipelines.keys.tmp.400000004.12", 25);
        const std::filesystem::path stay[] = {
            leave("pipelines.bin.tmp.400000004.1", 23), leave("pipelines.bin.tmp." + own + ".0", 25), leave("pipelines.bin", 999),
            leave("pipelines.keys", 999), leave("pipelines.bin.tmp.400000004", 25),
            leave("pipelines.bin.tmp.a.0", 25), leave("pipelines.bin.tmp.400000004.0.bin", 25), leave("save.gci.tmp.400000004.0", 25),
            leave("pipelines.bin.tmp.4000000040.0", 25)};
        check(cache::write(path, "beside") && !fs::exists(gone) && !fs::exists(gone_keys), "an older version's temporaries are removed");
        for (const auto& file : stay) check(fs::exists(file) && fs::remove(file), "a young one, a running program's and other files stay");
    }
    for (const auto& entry : fs::directory_iterator(root))
        check(entry.path().filename().native().find(fs::path(".tmp.").native()) == fs::path::string_type::npos, "no temporary files remain");
    fs::remove(path, ec);
    fs::remove(blocked, ec);
    fs::remove(root, ec);
    return failures ? 1 : 0;
}
