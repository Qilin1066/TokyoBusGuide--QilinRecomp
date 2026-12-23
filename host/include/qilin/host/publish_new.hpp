// A finished file put under a new name, never over a file that is there
// (POSIX; Windows' MoveFileExW without MOVEFILE_REPLACE_EXISTING does this
// itself). The rename that refuses to replace where the system and the file
// system have it; else a hard link (the source's name removed after it); else,
// on a file system without hard links (FAT and exFAT drives, some network and
// FUSE mounts, which refuse both), a look for the name and then a plain
// rename: the one way left, with a moment between the two in which another
// writer could take the name. False with errno EEXIST: the name was taken.
// Header-only: the file store, the captures and the settings' backups use it.
#pragma once

#if !defined(_WIN32)
#include <cerrno>
#include <cstdio>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#if defined(__linux__)
#include <sys/syscall.h>
#endif

namespace qilin::host {

inline bool publish_without_replacing(const char* source, const char* destination) {
#if defined(__linux__) && defined(SYS_renameat2)
    constexpr unsigned no_replace = 1;  // RENAME_NOREPLACE
    if (syscall(SYS_renameat2, AT_FDCWD, source, AT_FDCWD, destination, no_replace) == 0) return true;
    if (errno != ENOSYS && errno != EINVAL && errno != EOPNOTSUPP) return false;
#elif defined(__APPLE__) && defined(RENAME_EXCL)
    if (renamex_np(source, destination, RENAME_EXCL) == 0) return true;
    if (errno != EINVAL && errno != EOPNOTSUPP && errno != ENOTSUP) return false;
#endif
    if (link(source, destination) == 0) {
        (void)unlink(source);
        return true;
    }
    const int why = errno;
    if (why != EPERM && why != EOPNOTSUPP && why != ENOTSUP && why != ENOSYS) {
        errno = why;
        return false;
    }
    struct stat there {};
    if (lstat(destination, &there) == 0) {
        errno = EEXIST;
        return false;
    }
    if (errno != ENOENT) return false;
    return std::rename(source, destination) == 0;
}

}  // namespace qilin::host
#endif
