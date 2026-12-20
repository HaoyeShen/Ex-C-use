#include "ecu_profile.hpp"

#include <fcntl.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <unistd.h>
#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <stdexcept>
#include <utility>

namespace ecu::connect {
namespace {
using std::filesystem::path;
constexpr size_t size_limit = 16 << 20;

void check(bool ok) {
    if (!ok) throw std::runtime_error("客户端文件已更改、权限不足或路径异常。");
}

struct Descriptor {
    int fd;
    explicit Descriptor(int value) : fd(value) {}
    Descriptor(const Descriptor&) = delete;
    Descriptor(Descriptor&& other) noexcept : fd(std::exchange(other.fd, -1)) {}
    ~Descriptor() { if (fd >= 0) ::close(fd); }
};

struct stat metadata(int fd) {
    struct stat st{};
    check(fd >= 0 && ::fstat(fd, &st) == 0 && st.st_uid == ::getuid());
    return st;
}

// Walk relative to already opened parents. A symlink introduced between the
// inventory and the write must not redirect a patch outside this profile.
Descriptor parent(const path& home, const path& relative, bool create) {
    check(home.is_absolute() && relative.is_relative() && !relative.filename().empty());
    const int flags = O_RDONLY | O_CLOEXEC | O_NOFOLLOW | O_DIRECTORY;
    Descriptor dir(::open(home.c_str(), flags));
    metadata(dir.fd);
    for (const auto& part : relative.parent_path()) {
        check(part != ".." && part != "." && !part.empty());
        Descriptor child(::openat(dir.fd, part.c_str(), flags));
        if (child.fd < 0 && errno == ENOENT) {
            if (!create) return Descriptor(-1);
            check(::mkdirat(dir.fd, part.c_str(), 0700) == 0 || errno == EEXIST);
            child.fd = ::openat(dir.fd, part.c_str(), flags);
        }
        metadata(child.fd);
        std::swap(dir.fd, child.fd);
    }
    return dir;
}

File read_at(int dir, const path& name) {
    if (dir < 0) return std::nullopt;
    Descriptor f(::openat(dir, name.c_str(), O_RDONLY | O_CLOEXEC | O_NONBLOCK | O_NOFOLLOW));
    if (f.fd < 0 && errno == ENOENT) return std::nullopt;
    auto st = metadata(f.fd);
    check(S_ISREG(st.st_mode) && st.st_nlink == 1 && st.st_size >= 0 && size_t(st.st_size) <= size_limit);
    Snapshot value;
    value.mode = st.st_mode & 0777;
    value.data.resize(st.st_size);
    size_t done = 0;
    while (done < value.data.size()) {
        const auto n = ::read(f.fd, value.data.data() + done, value.data.size() - done);
        if (n < 0 && errno == EINTR) continue;
        check(n > 0);
        done += n;
    }
    auto after = metadata(f.fd);
    check(st.st_size == after.st_size && st.st_mtimespec.tv_sec == after.st_mtimespec.tv_sec &&
          st.st_mtimespec.tv_nsec == after.st_mtimespec.tv_nsec);
    return value;
}

void put(const path& home, const path& relative, const File& before, const File& after) {
    auto dir = parent(home, relative, after.has_value());
    auto name = relative.filename();
    check(dir.fd >= 0 && read_at(dir.fd, name) == before);
    const auto temp = ".ecu-" + std::to_string(::getpid()) + "-" + std::to_string(arc4random());
    if (!after) {
        // Remove only the exact file we examined. A concurrent edit is put back.
        check(::renameatx_np(dir.fd, name.c_str(), dir.fd, temp.c_str(), RENAME_EXCL) == 0);
        try {
            check(read_at(dir.fd, temp) == before && ::unlinkat(dir.fd, temp.c_str(), 0) == 0);
        } catch (...) {
            ::renameatx_np(dir.fd, temp.c_str(), dir.fd, name.c_str(), RENAME_EXCL);
            throw;
        }
        return;
    }
    check(after->data.size() <= size_limit);
    Descriptor f(::openat(dir.fd, temp.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC | O_NOFOLLOW, 0600));
    check(f.fd >= 0);
    bool remove_temp = true;
    try {
        check(::fchmod(f.fd, after->mode) == 0);
        size_t written = 0;
        while (written < after->data.size()) {
            const auto n = ::write(f.fd, after->data.data() + written, after->data.size() - written);
            if (n < 0 && errno == EINTR) continue;
            check(n > 0);
            written += n;
        }
        check(::fsync(f.fd) == 0 && read_at(dir.fd, name) == before);
        check(::renameatx_np(dir.fd, temp.c_str(), dir.fd, name.c_str(), before ? RENAME_SWAP : RENAME_EXCL) == 0);
        remove_temp = false;
        if (before) {
            try {
                check(read_at(dir.fd, temp) == before);
                check(::unlinkat(dir.fd, temp.c_str(), 0) == 0);
            } catch (...) {
                if (read_at(dir.fd, name) == after)
                    remove_temp = ::renameatx_np(dir.fd, temp.c_str(), dir.fd, name.c_str(), RENAME_SWAP) == 0;
                throw;
            }
        }
    } catch (...) {
        if (remove_temp) ::unlinkat(dir.fd, temp.c_str(), 0);
        throw;
    }
}
}  // namespace

File read_profile(const path& home, const path& relative) {
    const auto dir = parent(home, relative, false);
    return read_at(dir.fd, relative.filename());
}

void commit(const path& home, const std::vector<Change>& changes) {
    if (changes.empty()) return;
    Descriptor lock(::open(home.c_str(), O_RDONLY | O_CLOEXEC | O_NOFOLLOW | O_DIRECTORY));
    check(lock.fd >= 0 && ::flock(lock.fd, LOCK_EX | LOCK_NB) == 0);
    size_t done = 0;
    try {
        for (const auto& change : changes) {
            put(home, change.relative, change.before, change.after);
            ++done;
        }
    } catch (...) {
        while (done > 0) {
            const auto& undo = changes[--done];
            try {
                put(home, undo.relative, undo.after, undo.before);
            } catch (...) {
                // A newer user edit wins even during rollback.
            }
        }
        throw;
    }
}

}  // namespace ecu::connect
