#pragma once

#include <cstdint>
#include <filesystem>
#include <string>

namespace fa {

// Writes a file durably: the bytes go to a temporary file in the target's
// directory, which is flushed to disk and then renamed over the target. Until
// commit() succeeds the target is untouched, so a cancelled or failed write
// (an update interrupted halfway, a full disk, Ctrl+C) never leaves a truncated
// file under the final name. If the object is destroyed without a successful
// commit(), the temporary file is removed.
//
// A symlinked target is resolved first, so the link keeps pointing at the
// rewritten file. An existing target's permission bits are carried over.
class AtomicFile {
public:
    AtomicFile() = default;
    ~AtomicFile();
    AtomicFile(const AtomicFile&) = delete;
    AtomicFile& operator=(const AtomicFile&) = delete;

    bool open(const std::filesystem::path& target, std::string& error);
    bool write(const void* data, std::size_t size, std::string& error);
    // Flushes, closes and renames over the target (replacing it).
    bool commit(std::string& error);
    // Closes and removes the temporary file; the target stays as it was.
    void discard();

    const std::filesystem::path& temp_path() const { return temp_; }

private:
    std::filesystem::path target_;
    std::filesystem::path temp_;
    int slot_ = -1;
#ifdef _WIN32
    void* handle_ = nullptr;
#else
    int fd_ = -1;
#endif
};

// Removes every temporary file of an AtomicFile still open in this process.
// Async-signal-safe: meant for SIGINT/SIGTERM handlers and the Windows console
// control handler, so an interrupted run leaves no stray temporaries behind.
void remove_pending_temp_files() noexcept;

}  // namespace fa
