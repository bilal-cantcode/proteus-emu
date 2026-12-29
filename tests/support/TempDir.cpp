#include "TempDir.h"

#include <atomic>
#include <chrono>
#include <filesystem>
#include <fstream>

namespace fs = std::filesystem;

namespace proteus::qa {
namespace {
std::atomic<unsigned> g_counter{0};
}

TempDir::TempDir(const std::string& tag) {
    const auto now = std::chrono::steady_clock::now().time_since_epoch().count();
    const unsigned n = g_counter.fetch_add(1);
    const fs::path base = fs::temp_directory_path()
                        / ("proteus-qa-" + tag + "-" + std::to_string(now) + "-"
                           + std::to_string(n));
    std::error_code ec;
    fs::create_directories(base, ec);
    path_ = base.string();
}

TempDir::~TempDir() {
    if (path_.empty()) return;
    std::error_code ec;
    fs::remove_all(path_, ec);
}

std::string TempDir::write(const std::string& relative,
                           const std::vector<std::uint8_t>& bytes) const {
    const fs::path full = fs::path(path_) / relative;
    std::error_code ec;
    fs::create_directories(full.parent_path(), ec);
    std::ofstream out(full, std::ios::binary | std::ios::trunc);
    if (!out) return {};
    if (!bytes.empty()) {
        out.write(reinterpret_cast<const char*>(bytes.data()),
                  static_cast<std::streamsize>(bytes.size()));
    }
    out.close();
    return full.string();
}

std::string TempDir::writeTruncatedCopy(const std::string& relative,
                                        const std::string& sourcePath,
                                        std::size_t bytes) const {
    std::ifstream in(sourcePath, std::ios::binary);
    if (!in) return {};
    std::vector<std::uint8_t> buf(bytes);
    in.read(reinterpret_cast<char*>(buf.data()), static_cast<std::streamsize>(bytes));
    buf.resize(static_cast<std::size_t>(in.gcount()));
    return write(relative, buf);
}

std::size_t TempDir::fileSize(const std::string& path) {
    std::error_code ec;
    const auto n = fs::file_size(path, ec);
    if (ec) return 0;
    return static_cast<std::size_t>(n);
}

}  // namespace proteus::qa
