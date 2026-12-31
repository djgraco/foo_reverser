#include "../src/macos_file.h"
#include <filesystem>
#include <cstdlib>
#include <fstream>
#include <iostream>
#include <stdexcept>
#include <unistd.h>

namespace fs = std::filesystem;
using namespace foo_reverser::network_file;

int main() {
    // mkdtemp makes an isolated directory and avoids races with other tests.
    auto name = (fs::temp_directory_path() / "foo-reverser-test-XXXXXX").string();
    if (!::mkdtemp(name.data())) throw std::runtime_error("mkdtemp failed");
    struct cleanup {
        fs::path path;
        ~cleanup() { std::error_code ec; fs::remove_all(path, ec); }
    } dir{fs::path(name)};
    const auto file = dir.path / "test #1 %.wav";
    std::ofstream(file) << "fixture";
    struct statfs volume{};
    if (::statfs(file.c_str(), &volume) != 0) throw std::runtime_error("statfs failed");
    const auto expected = (volume.f_flags & MNT_LOCAL) == 0;
    if (macos_volume_is_network(file.c_str()) != expected)
        throw std::runtime_error("Volume classification mismatch");
    const auto link = dir.path / "link";
    fs::create_symlink(file, link);
    if (macos_volume_is_network(link.c_str()) != expected)
        throw std::runtime_error("Symlink volume classification mismatch");
    const auto fifo = dir.path / "pipe";
    if (::mkfifo(fifo.c_str(), 0600) != 0) throw std::runtime_error("mkfifo failed");
    for (const auto& bad : {dir.path, fifo, dir.path / "missing", fs::path("/dev/null")}) {
        try {
            (void)macos_volume_is_network(bad.c_str());
        } catch (const source_error&) {
            continue;
        }
        throw std::runtime_error("Non-regular file accepted");
    }
    std::cout << "Native macOS stat/statfs, local volume, symlink, FIFO, directory and device tests passed\n";
}
