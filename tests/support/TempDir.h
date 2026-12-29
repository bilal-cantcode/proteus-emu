// A scratch directory for fixtures that have to exist as files, because MappedFile::open takes
// a path. Removed on destruction, so a failing test leaves nothing behind in the tree and no
// fixture derived from banks/ ever reaches a commit.
#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace proteus::qa {

class TempDir {
public:
    explicit TempDir(const std::string& tag);
    ~TempDir();

    TempDir(const TempDir&) = delete;
    TempDir& operator=(const TempDir&) = delete;

    const std::string& path() const noexcept { return path_; }

    /// Writes `bytes` to `<path>/<relative>`, creating parent directories. Returns the full path.
    std::string write(const std::string& relative, const std::vector<std::uint8_t>& bytes) const;

    /// Copies the first `bytes` bytes of `sourcePath` to `<path>/<relative>`. Used to derive a
    /// truncated fixture from a real bank at run time. Returns the full path, or "" on failure.
    std::string writeTruncatedCopy(const std::string& relative, const std::string& sourcePath,
                                   std::size_t bytes) const;

    /// Size of a file on disk, or 0 if it cannot be read.
    static std::size_t fileSize(const std::string& path);

private:
    std::string path_;
};

}  // namespace proteus::qa
