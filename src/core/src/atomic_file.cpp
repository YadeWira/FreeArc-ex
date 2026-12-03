#include "fa/atomic_file.h"

#include <atomic>
#include <cerrno>
#include <cstring>

#ifdef _WIN32
#include <windows.h>
#else
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

namespace fa {
namespace {

#ifdef _WIN32
using PathChar = wchar_t;
#else
using PathChar = char;
#endif

// Temporaries still open, kept as plain arrays so a signal handler can remove
// them without allocating. A slot is in use while `used` is set.
constexpr int kSlots = 8;
constexpr std::size_t kPathMax = 4096;
PathChar g_paths[kSlots][kPathMax];
std::atomic<bool> g_used[kSlots];

int claim_slot(const std::filesystem::path& temp)
{
    const auto& native = temp.native();
    if (native.size() >= kPathMax) return -1;
    for (int i = 0; i < kSlots; ++i) {
        bool expected = false;
        if (g_used[i].compare_exchange_strong(expected, true)) {
            // Mark it unusable for the handler while the path is copied in.
            g_paths[i][0] = 0;
            std::memcpy(g_paths[i], native.c_str(), (native.size() + 1) * sizeof(PathChar));
            return i;
        }
    }
    return -1;  // more than kSlots writes at once: still works, just not signal-cleaned
}

void release_slot(int slot)
{
    if (slot < 0) return;
    g_paths[slot][0] = 0;
    g_used[slot].store(false);
}

#ifndef _WIN32
std::string errno_text()
{
    return std::strerror(errno);
}
#endif

#ifdef _WIN32
std::string last_error_text()
{
    return "Windows error " + std::to_string(GetLastError());
}
#endif

std::filesystem::path resolve_target(const std::filesystem::path& target)
{
#ifdef _WIN32
    // libstdc++ on Windows does not report reparse points as symlinks: ask the
    // system for the final path of a linked archive instead.
    const DWORD attrs = GetFileAttributesW(target.c_str());
    if (attrs != INVALID_FILE_ATTRIBUTES && (attrs & FILE_ATTRIBUTE_REPARSE_POINT) != 0) {
        HANDLE h = CreateFileW(target.c_str(), 0,
                               FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
                               OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, nullptr);
        if (h != INVALID_HANDLE_VALUE) {
            wchar_t buf[kPathMax];
            const DWORD n = GetFinalPathNameByHandleW(h, buf, kPathMax, FILE_NAME_NORMALIZED);
            CloseHandle(h);
            if (n > 0 && n < kPathMax) {
                std::wstring final_path(buf, n);
                if (final_path.rfind(L"\\\\?\\UNC\\", 0) == 0) {
                    final_path = L"\\\\" + final_path.substr(8);
                } else if (final_path.rfind(L"\\\\?\\", 0) == 0) {
                    final_path = final_path.substr(4);
                }
                return std::filesystem::path(final_path);
            }
        }
    }
#endif
    std::error_code ec;
    if (std::filesystem::is_symlink(std::filesystem::symlink_status(target, ec))) {
        const auto resolved = std::filesystem::canonical(target, ec);
        if (!ec) return resolved;
    }
    return target;
}

}  // namespace

void remove_pending_temp_files() noexcept
{
    for (int i = 0; i < kSlots; ++i) {
        if (!g_used[i].load() || g_paths[i][0] == 0) continue;
#ifdef _WIN32
        // The handle was opened with FILE_SHARE_DELETE: the file goes away when
        // the process closes it on exit.
        DeleteFileW(g_paths[i]);
#else
        ::unlink(g_paths[i]);
#endif
    }
}

AtomicFile::~AtomicFile()
{
    discard();
}

bool AtomicFile::open(const std::filesystem::path& target, std::string& error)
{
    discard();
    target_ = resolve_target(target);
    std::filesystem::path dir = target_.parent_path();
    const std::string base = target_.filename().string();

    static std::atomic<unsigned> counter{0};
#ifdef _WIN32
    const unsigned long pid = GetCurrentProcessId();
#else
    const unsigned long pid = static_cast<unsigned long>(::getpid());
#endif
    for (int attempt = 0; attempt < 100; ++attempt) {
        const std::string name = base + ".fa-ex-" + std::to_string(pid) + "-" +
                                 std::to_string(counter.fetch_add(1)) + ".tmp";
        temp_ = dir.empty() ? std::filesystem::path(name) : dir / name;
#ifdef _WIN32
        HANDLE h = CreateFileW(temp_.c_str(), GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_DELETE,
                               nullptr, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (h == INVALID_HANDLE_VALUE) {
            if (GetLastError() == ERROR_FILE_EXISTS) continue;
            error = "cannot create '" + temp_.string() + "': " + last_error_text();
            temp_.clear();
            return false;
        }
        handle_ = h;
#else
        mode_t mode = 0666;
        struct stat st {};
        if (::stat(target_.c_str(), &st) == 0) mode = st.st_mode & 07777;
        const int fd = ::open(temp_.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, mode);
        if (fd < 0) {
            if (errno == EEXIST) continue;
            error = "cannot create '" + temp_.string() + "': " + errno_text();
            temp_.clear();
            return false;
        }
        // open() applies the umask; keep the original archive's bits exactly.
        if (mode != 0666) ::fchmod(fd, mode);
        fd_ = fd;
#endif
        slot_ = claim_slot(temp_);
        return true;
    }
    error = "cannot create a temporary file next to '" + target_.string() + "'";
    temp_.clear();
    return false;
}

bool AtomicFile::write(const void* data, std::size_t size, std::string& error)
{
    const auto* p = static_cast<const std::uint8_t*>(data);
    while (size > 0) {
#ifdef _WIN32
        const DWORD chunk = size > (1u << 30) ? (1u << 30) : static_cast<DWORD>(size);
        DWORD written = 0;
        if (!WriteFile(static_cast<HANDLE>(handle_), p, chunk, &written, nullptr) || written == 0) {
            error = "write error on '" + temp_.string() + "': " + last_error_text();
            return false;
        }
#else
        const ssize_t written = ::write(fd_, p, size);
        if (written < 0) {
            if (errno == EINTR) continue;
            error = "write error on '" + temp_.string() + "': " + errno_text();
            return false;
        }
#endif
        p += written;
        size -= static_cast<std::size_t>(written);
    }
    return true;
}

bool AtomicFile::commit(std::string& error)
{
#ifdef _WIN32
    HANDLE h = static_cast<HANDLE>(handle_);
    const bool flushed = FlushFileBuffers(h) != 0;
    CloseHandle(h);
    handle_ = nullptr;
    if (!flushed) {
        error = "cannot flush '" + temp_.string() + "': " + last_error_text();
        discard();
        return false;
    }
    if (!MoveFileExW(temp_.c_str(), target_.c_str(),
                     MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
        error = "cannot replace '" + target_.string() + "': " + last_error_text();
        discard();
        return false;
    }
#else
    if (::fsync(fd_) != 0) {
        error = "cannot flush '" + temp_.string() + "': " + errno_text();
        discard();
        return false;
    }
    if (::close(fd_) != 0) {
        fd_ = -1;
        error = "write error on '" + temp_.string() + "': " + errno_text();
        discard();
        return false;
    }
    fd_ = -1;
    if (::rename(temp_.c_str(), target_.c_str()) != 0) {
        error = "cannot replace '" + target_.string() + "': " + errno_text();
        discard();
        return false;
    }
    // Make the rename itself durable.
    const std::filesystem::path dir =
        target_.parent_path().empty() ? std::filesystem::path(".") : target_.parent_path();
    const int dfd = ::open(dir.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    if (dfd >= 0) {
        ::fsync(dfd);
        ::close(dfd);
    }
#endif
    release_slot(slot_);
    slot_ = -1;
    temp_.clear();
    return true;
}

void AtomicFile::discard()
{
#ifdef _WIN32
    if (handle_ != nullptr) {
        CloseHandle(static_cast<HANDLE>(handle_));
        handle_ = nullptr;
    }
#else
    if (fd_ >= 0) {
        ::close(fd_);
        fd_ = -1;
    }
#endif
    if (!temp_.empty()) {
        std::error_code ec;
        std::filesystem::remove(temp_, ec);
        temp_.clear();
    }
    release_slot(slot_);
    slot_ = -1;
}

}  // namespace fa
