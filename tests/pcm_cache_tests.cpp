#include "../src/pcm_cache.h"

#include <array>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <limits>
#include <random>
#include <string>
#include <system_error>
#include <vector>

namespace {

using foo_reverser::pcm::hybrid_pcm_cache;
using foo_reverser::pcm::pcm_format;
using foo_reverser::pcm::temporary_pcm_file;
namespace fs = std::filesystem;

void require(bool condition, const char* message) {
    if (!condition) throw std::runtime_error(message);
}

template <typename Exception, typename F>
void expect_exception(F&& func, const char* message) {
    bool thrown = false;
    try {
        func();
    } catch (const Exception&) {
        thrown = true;
    }
    require(thrown, message);
}

struct cancelled : std::exception {};
struct test_abort {
    bool stopped = false;
    void check() const {
        if (stopped) throw cancelled{};
    }
};

struct disk_state {
    fs::path directory;
    std::size_t opens = 0, closes = 0, writes = 0;
    bool fail_open = false, fail_write = false, fail_read = false, cancel_write = false;
    bool fail_alloc = false;
};

// A real file backend for independent tests on both Windows and Linux.
// A unique directory is atomically reserved; only its own file is removed.
class test_disk final : public temporary_pcm_file<test_abort> {
public:
    explicit test_disk(disk_state& state) : state_(state) {
        if (state_.fail_open) throw std::runtime_error("Injected temp-file open failure");
        std::random_device random;
        const auto root = fs::temp_directory_path();
        const auto stamp = std::chrono::steady_clock::now().time_since_epoch().count();
        for (int attempt = 0; attempt < 32; ++attempt) {
            directory_ = root / ("foo_reverser_test_" + std::to_string(stamp) + "_" +
                                 std::to_string(random()) + "_" + std::to_string(attempt));
            if (fs::create_directory(directory_)) {
                try {
                    state_.directory = directory_;
                    stream_.open(directory_ / "pcm.bin",
                                 std::ios::in | std::ios::out | std::ios::binary | std::ios::trunc);
                    if (!stream_) throw std::runtime_error("Could not open test PCM file");
                } catch (...) {
                    if (stream_.is_open()) stream_.close();
                    cleanup();
                    throw;
                }
                ++state_.opens;
                return;
            }
        }
        throw std::runtime_error("Could not create unique test directory");
    }

    ~test_disk() override {
        stream_.close();
        cleanup();
        ++state_.closes;
    }

    void write_at(std::uint64_t offset, std::span<const std::byte> data, test_abort& abort) override {
        abort.check();
        ++state_.writes;
        stream_.clear();
        stream_.seekp(static_cast<std::streamoff>(offset));
        // Simulate an interrupted write AFTER some bytes reach the file.
        const auto amount = state_.fail_write || state_.cancel_write ? data.size() / 2 : data.size();
        stream_.write(reinterpret_cast<const char*>(data.data()), static_cast<std::streamsize>(amount));
        if (!stream_) throw std::runtime_error("Test PCM file write failed");
        if (state_.fail_write) throw std::runtime_error("Injected partial write failure");
        if (state_.cancel_write) {
            abort.stopped = true;
            abort.check();
        }
    }

    void read_at(std::uint64_t offset, std::span<std::byte> data, test_abort& abort) override {
        abort.check();
        if (state_.fail_read) throw std::runtime_error("Injected PCM file read failure");
        stream_.clear();
        stream_.seekg(static_cast<std::streamoff>(offset));
        stream_.read(reinterpret_cast<char*>(data.data()), static_cast<std::streamsize>(data.size()));
        if (!stream_) throw std::runtime_error("Test PCM file short read");
    }

private:
    void cleanup() noexcept {
        std::error_code ec;
        fs::remove(directory_ / "pcm.bin", ec);
        ec.clear();
        fs::remove(directory_, ec);
    }
    disk_state& state_;
    fs::path directory_;
    std::fstream stream_;
};

template <typename S>
using cache_t = hybrid_pcm_cache<S, test_abort>;

template <typename S>
auto factory(disk_state& state) -> typename cache_t<S>::file_factory {
    return [&state](test_abort& abort) {
        abort.check();
        if (state.fail_alloc) throw std::bad_alloc{};
        return std::make_unique<test_disk>(state);
    };
}

template <typename S>
using bits_t = std::conditional_t<std::is_same_v<S, float>, std::uint32_t, std::uint64_t>;

template <typename S>
std::vector<S> patterned_pcm(std::size_t count) {
    using U = bits_t<S>;
    std::vector<U> bits(count);
    U state = static_cast<U>(0x12345678u);
    for (auto& sample : bits) {
        state ^= static_cast<U>(state << 13);
        state ^= static_cast<U>(state >> 17);
        state ^= static_cast<U>(state << 5);
        sample = state;
    }
    std::vector<S> data(count);
    if (!bits.empty()) std::memcpy(data.data(), bits.data(), count * sizeof(S));
    return data;
}

template <typename S>
std::vector<S> special_pcm() {
    // Includes signed zero, beyond-full-scale values, subnormals, infinities,
    // quiet/signaling NaNs with payloads, and ordinary nonzero samples.
    std::array<bits_t<S>, 14> bits{};
    if constexpr (std::is_same_v<S, float>) {
        bits = {0x00000000u, 0x80000000u, 0x40000000u, 0xc0000000u,
                0x00000001u, 0x80000001u, 0x7f800000u, 0xff800000u,
                0x7fc01234u, 0x7f801234u, 0xffc05678u, 0x3f800000u,
                0x3e800000u, 0xbe800000u};
    } else {
        bits = {0x0000000000000000ull, 0x8000000000000000ull,
                0x4000000000000000ull, 0xc000000000000000ull,
                0x0000000000000001ull, 0x8000000000000001ull,
                0x7ff0000000000000ull, 0xfff0000000000000ull,
                0x7ff8000000001234ull, 0x7ff0000000001234ull,
                0xfff8000000005678ull, 0x3ff0000000000000ull,
                0x3fd0000000000000ull, 0xbfd0000000000000ull};
    }
    std::vector<S> data(bits.size());
    std::memcpy(data.data(), bits.data(), data.size() * sizeof(S));
    return data;
}

template <typename S>
void check_slice(cache_t<S>& cache, const std::vector<S>& source, std::uint64_t position,
                 std::size_t requested, test_abort& abort) {
    const auto channels = cache.format().channels;
    const auto total = source.size() / channels;
    auto output = patterned_pcm<S>((requested + 1) * channels);
    std::vector<std::byte> original(output.size() * sizeof(S));
    std::memcpy(original.data(), output.data(), original.size());
    const auto n = cache.read_reversed(position, std::span<S>{output}.first(requested * channels), abort);
    const auto expected = position >= total ? 0u : std::min(requested, total - static_cast<std::size_t>(position));
    require(n == expected, "Wrong number of frames returned");
    const auto frame_bytes = channels * sizeof(S);
    for (std::size_t f = 0; f < n; ++f) {
        const auto index = total - 1 - static_cast<std::size_t>(position) - f;
        require(std::memcmp(output.data() + f * channels, source.data() + index * channels,
                            frame_bytes) == 0, "Cache returned incorrect PCM bits or channel order");
    }
    const auto used = n * frame_bytes;
    require(std::memcmp(reinterpret_cast<const std::byte*>(output.data()) + used,
                        original.data() + used, original.size() - used) == 0,
            "Read changed data beyond the returned frames");
}

template <typename S>
void test_storage_paths() {
    test_abort abort;
    const pcm_format format{44100, 2, 3};
    const auto data = special_pcm<S>();
    const auto frame = format.channels * sizeof(S);
    for (const std::size_t limit : {std::size_t{0}, frame - 1, frame * 3, frame * 7, frame * 7 + 1}) {
        disk_state state;
        {
            cache_t<S> cache(format, factory<S>(state), limit);
            cache.append(format, std::span<const S>{data}.first(6), abort);
            require(cache.ram_allocated_bytes() <= limit, "RAM budget exceeded");
            require(cache.uses_disk() == (3 * frame > limit), "Incorrect spill threshold");
            cache.append(format, std::span<const S>{data}.subspan(6), abort);
            require(cache.frame_count() == 7, "Wrong frame count");
            require(cache.size_bytes() == 7 * frame, "Wrong byte count");
            require(cache.uses_disk() == (7 * frame > limit), "Incorrect final backend");
            if (cache.uses_disk()) require(cache.ram_allocated_bytes() == 0, "RAM retained after spill");
            cache.seal();
            for (std::uint64_t pos : std::array<std::uint64_t, 7>{0, 1, 3, 6, 7, 8, UINT64_MAX}) {
                for (std::size_t n : {0u, 1u, 3u, 10u}) {
                    check_slice(cache, data, pos, n, abort);
                }
            }
        }
        require(state.opens == state.closes, "Temporary file was not closed");
        if (state.opens) require(!fs::exists(state.directory), "Temporary test file was not removed");
    }
}

template <typename S>
void test_block_boundaries() {
    test_abort abort;
    const pcm_format format{192000, 6, 0x3f};
    // Six channels deliberately straddle 1 MiB block boundaries.
    constexpr std::size_t block = 1024u * 1024u;
    const auto frame_bytes = format.channels * sizeof(S);
    const auto boundary = block / frame_bytes;
    const auto frames = boundary * 2 + 11;
    const auto data = patterned_pcm<S>(frames * format.channels);
    for (const auto limit : {foo_reverser::pcm::ram_cache_limit_bytes(1),
                             foo_reverser::pcm::ram_cache_limit_bytes(3)}) {
        disk_state state;
        cache_t<S> cache(format, factory<S>(state), limit);
        for (std::size_t pos = 0; pos < frames;) {
            const auto n = std::min<std::size_t>(1237, frames - pos);
            cache.append(format, std::span<const S>{data}.subspan(pos * format.channels, n * format.channels), abort);
            require(cache.ram_allocated_bytes() <= limit, "RAM allocation exceeded limit at block boundary");
            pos += n;
        }
        require(cache.uses_disk() == (data.size() * sizeof(S) > limit),
                "Configured RAM limit did not select the expected storage backend");
        if (cache.uses_disk()) require(cache.ram_allocated_bytes() == 0, "RAM retained after spill");
        cache.seal();
        require(cache.format() == format, "PCM format changed");
        // Whole-track read, a long disk I/O, and random-position reads.
        check_slice(cache, data, 0, frames, abort);
        check_slice(cache, data, boundary - 1, 21, abort);
        check_slice(cache, data, boundary + 1, 17, abort);
        check_slice(cache, data, frames - 2, 11, abort);
    }
}

void test_ram_cache_limit_config() {
    using namespace foo_reverser::pcm;
    constexpr std::size_t mib = 1024u * 1024u;
    require(default_ram_cache_mib == 64, "Default RAM setting changed");
    require(cache_t<float>::default_ram_limit == 64 * mib, "Wrong default PCM RAM limit");
    require(cache_t<double>::default_ram_limit == 64 * mib, "Wrong default PCM RAM limit");
    require(max_ram_cache_mib == (sizeof(std::size_t) <= 4 ? 1024 : 4096), "Wrong architecture cap");
    require(ram_cache_limit_bytes(0) == 0, "Disk-only setting must allocate no PCM RAM");
    require(ram_cache_limit_bytes(1) == mib, "Wrong MiB conversion");
    require(ram_cache_limit_bytes(64) == 64 * mib, "Wrong default MiB conversion");
    require(ram_cache_limit_bytes(-1) == 0, "Negative RAM setting not clamped");
    require(ram_cache_limit_bytes((std::numeric_limits<std::int64_t>::min)()) == 0,
            "Minimum integer RAM setting not clamped");
    const auto maximum_bytes = static_cast<std::uint64_t>(max_ram_cache_mib) * mib;
    require(ram_cache_limit_bytes(max_ram_cache_mib) == maximum_bytes, "Maximum RAM limit overflowed");
    require(ram_cache_limit_bytes(max_ram_cache_mib + 1) == maximum_bytes, "RAM setting above cap not clamped");
    require(ram_cache_limit_bytes((std::numeric_limits<std::int64_t>::max)()) == maximum_bytes,
            "Maximum integer RAM setting not clamped before conversion");
    std::cout << "RAM cache setting tests passed (default, MiB conversion, bounds, overflow)\n";
}

void test_unknown_cache_limit_config() {
    using namespace foo_reverser::pcm;
    constexpr std::uint64_t mib = 1024ull * 1024;
    require(default_unknown_cache_mib == 8192, "Wrong default unknown-length PCM limit");
    require(unknown_cache_limit_bytes(8192) == 8ull * 1024 * mib, "8 GiB limit was truncated");
    require(unknown_cache_limit_bytes(0) == mib, "Zero must not disable the total limit");
    require(unknown_cache_limit_bytes((std::numeric_limits<std::int64_t>::min)()) == mib,
            "Negative total limit not clamped");
    require(unknown_cache_limit_bytes((std::numeric_limits<std::int64_t>::max)()) ==
            static_cast<std::uint64_t>(max_unknown_cache_mib) * mib,
            "Oversized total limit not clamped before conversion");
    const auto unknown = cache_policy_for_source(0.0, default_unknown_cache_mib);
    require(unknown.unknown_duration && unknown.max_pcm_bytes == unknown_cache_limit_bytes(8192),
            "Unknown source is not capped");
    const auto known = cache_policy_for_source(0.001, 1);
    require(!known.unknown_duration && known.max_pcm_bytes == max_supported_pcm_bytes,
            "Positive duration was subject to the unknown-source cap");
    const auto http_known = cache_policy_for_source(0.001, 1, true);
    const auto http_unknown = cache_policy_for_source(0.0, 1, true);
    require(!http_known.unknown_duration && http_known.max_pcm_bytes == mib,
            "Known-duration HTTP source bypassed PCM cap");
    require(http_unknown.unknown_duration && http_unknown.max_pcm_bytes == mib,
            "Unknown-duration HTTP source bypassed PCM cap");
    for (double duration : {-1.0, (std::numeric_limits<double>::quiet_NaN)(),
                           (std::numeric_limits<double>::infinity)(),
                           -(std::numeric_limits<double>::infinity)()}) {
        expect_exception<std::invalid_argument>([&] { (void)cache_policy_for_source(duration, 8192); },
                                                "Invalid duration accepted as unknown");
    }
    std::cout << "Unknown-length PCM budget tests passed (64-bit conversion, bounds, duration classification)\n";
}

template <typename S>
void test_total_cache_limit() {
    using foo_reverser::pcm::pcm_cache_limit_exceeded;
    test_abort abort;
    const pcm_format format{48000, 2, 3};
    const auto data = patterned_pcm<S>(12);
    const auto samples = std::span<const S>{data};
    const auto frame_bytes = format.channels * sizeof(S);
    const auto total_limit = 5 * frame_bytes;

    // RAM-only, forced disk, and spill from RAM to disk.
    for (auto ram_limit : {std::size_t{0}, 2 * frame_bytes, 10 * frame_bytes}) {
        disk_state state;
        {
            cache_t<S> cache(format, factory<S>(state), ram_limit, total_limit);
            expect_exception<pcm_cache_limit_exceeded>([&] { cache.append(format, samples, abort); },
                                                        "Oversized first chunk accepted");
            require(cache.size_bytes() == 0 && cache.ram_allocated_bytes() == 0 && state.opens == 0,
                    "Oversized first chunk allocated or opened disk storage");
            cache.append(format, samples.first(4), abort);
            const auto writes = state.writes;
            const auto allocated = cache.ram_allocated_bytes();
            expect_exception<pcm_cache_limit_exceeded>([&] { cache.append(format, samples.subspan(4), abort); },
                                                        "Oversized subsequent chunk accepted");
            require(cache.frame_count() == 2 && state.writes == writes &&
                    cache.ram_allocated_bytes() == allocated,
                    "Limit failure wrote or allocated PCM");
            cache.append(format, samples.subspan(4, 6), abort);
            require(cache.frame_count() == 5 && cache.size_bytes() == total_limit,
                    "Exactly-at-limit PCM not accepted");
            require(cache.ram_allocated_bytes() <= total_limit, "RAM budget exceeded total budget");
            const auto last_write = state.writes;
            expect_exception<pcm_cache_limit_exceeded>([&] {
                cache.append(format, samples.last(2), abort);
            }, "One frame beyond the total budget accepted");
            require(cache.size_bytes() == total_limit && state.writes == last_write,
                    "Limit failure appended bytes");
            cache.seal();
            check_slice(cache, std::vector<S>(data.begin(), data.begin() + 10), 0, 5, abort);
        }
        require(state.opens == state.closes, "Capped cache leaked its file");
        if (state.opens) require(!fs::exists(state.directory), "Capped cache left a temp directory");
    }

    // Fault while moving to disk below the total cap: retain committed RAM
    // and ensure no damaged state or temp handle after the failure/retry.
    disk_state state;
    {
        cache_t<S> cache(format, factory<S>(state), 2 * frame_bytes, total_limit);
        cache.append(format, samples.first(4), abort);
        state.fail_alloc = true;
        expect_exception<std::bad_alloc>([&] { cache.append(format, samples.subspan(4, 2), abort); },
                                         "Disk backend allocation failure ignored");
        require(cache.frame_count() == 2 && !cache.uses_disk() && state.opens == 0,
                "Allocation failure changed committed cache");
        state.fail_alloc = false;
        cache.append(format, samples.subspan(4, 6), abort);
        cache.seal();
        check_slice(cache, std::vector<S>(data.begin(), data.begin() + 10), 0, 5, abort);
    }
    require(state.opens == state.closes && !fs::exists(state.directory),
            "Allocation failure/retry leaked temp storage");
}

template <typename S>
void test_invalid_and_empty() {
    test_abort abort;
    disk_state state;
    const pcm_format format{48000, 2, 3};
    const auto make = factory<S>(state);
    expect_exception<std::invalid_argument>([&] { cache_t<S> bad({0, 2, 3}, make); }, "Accepted zero sample rate");
    expect_exception<std::invalid_argument>([&] { cache_t<S> bad({48000, 0, 0}, make); }, "Accepted zero channels");
    expect_exception<std::invalid_argument>([&] { cache_t<S> bad(format, {}); }, "Accepted missing factory");

    cache_t<S> cache(format, make);
    auto data = patterned_pcm<S>(5);
    expect_exception<std::logic_error>([&] { cache.read_reversed(0, std::span<S>{data}.first(4), abort); }, "Read unsealed cache");
    expect_exception<std::invalid_argument>([&] { cache.append(format, data, abort); }, "Accepted incomplete frame");
    expect_exception<std::invalid_argument>([&] { cache.append({44100, 2, 3}, {}, abort); }, "Accepted format change");
    expect_exception<std::invalid_argument>([&] { cache.append({48000, 2, 0}, {}, abort); }, "Accepted channel-mask change");
    abort.stopped = true;
    expect_exception<cancelled>([&] { cache.append(format, std::span<const S>{data}.first(4), abort); }, "Ignored cancellation");
    abort.stopped = false;
    require(cache.frame_count() == 0 && !cache.uses_disk(), "Invalid input changed cache");
    cache.append(format, {}, abort);
    cache.seal();
    require(cache.read_reversed(0, std::span<S>{data}.first(4), abort) == 0, "Empty cache not at EOF");
    expect_exception<std::logic_error>([&] { cache.append(format, {}, abort); }, "Append accepted after seal");
    expect_exception<std::invalid_argument>([&] { cache.read_reversed(0, data, abort); }, "Accepted invalid output layout");
}

template <typename S>
void test_failures() {
    test_abort abort;
    const pcm_format format{48000, 2, 3};
    auto data = patterned_pcm<S>(8);
    const auto first = std::span<const S>{data}.first(4);
    const auto second = std::span<const S>{data}.subspan(4);
    disk_state state;
    {
        cache_t<S> cache(format, factory<S>(state), 4 * sizeof(S));
        cache.append(format, first, abort);
        state.fail_open = true;
        expect_exception<std::runtime_error>([&] { cache.append(format, second, abort); }, "Ignored temp open error");
        state.fail_open = false;
        state.fail_write = true;
        expect_exception<std::runtime_error>([&] { cache.append(format, second, abort); }, "Ignored spill write error");
        require(!cache.uses_disk() && cache.frame_count() == 2, "Failed spill changed committed data");
        require(state.opens == state.closes && !fs::exists(state.directory), "Failed spill leaked temporary file");
        state.fail_write = false;
        state.cancel_write = true;
        expect_exception<cancelled>([&] { cache.append(format, second, abort); }, "Ignored cancellation during spill");
        require(!cache.uses_disk() && cache.frame_count() == 2, "Cancelled spill changed committed data");
        require(state.opens == state.closes && !fs::exists(state.directory), "Cancelled spill leaked file");
        state.cancel_write = false;
        abort.stopped = false;
        cache.append(format, second, abort);
        require(cache.uses_disk() && cache.frame_count() == 4, "Failed retry of spill");
        state.fail_write = true;
        expect_exception<std::runtime_error>([&] { cache.append(format, first, abort); }, "Ignored disk append error");
        require(cache.frame_count() == 4, "Failed disk append committed extra bytes");
        state.fail_write = false;
        cache.seal();
        state.fail_read = true;
        auto out = patterned_pcm<S>(4);
        expect_exception<std::runtime_error>([&] { cache.read_reversed(0, out, abort); }, "Ignored disk read error");
        state.fail_read = false;
        abort.stopped = true;
        expect_exception<cancelled>([&] { cache.read_reversed(0, out, abort); }, "Ignored read cancellation");
        abort.stopped = false;
        check_slice(cache, data, 0, 4, abort);
    }
    require(state.opens == state.closes && !fs::exists(state.directory), "Disk cache not cleaned up");
}

// Sparse, instrumented backend: test addressing beyond 4 GiB without writing
// gigabytes to CI storage. It returns zeroes and checks requested offsets.
struct large_state {
    std::uint64_t end = 0, last_read = 0;
};
class large_file final : public temporary_pcm_file<test_abort> {
public:
    explicit large_file(large_state& state) : state_(state) {}
    void write_at(std::uint64_t offset, std::span<const std::byte> data, test_abort& abort) override {
        abort.check();
        require(offset == state_.end, "Large-offset append wrapped or skipped");
        state_.end += data.size();
    }
    void read_at(std::uint64_t offset, std::span<std::byte> data, test_abort& abort) override {
        abort.check();
        require(offset <= state_.end && data.size() <= state_.end - offset, "Large-offset read out of bounds");
        state_.last_read = offset;
        std::fill(data.begin(), data.end(), std::byte{0});
    }
private:
    large_state& state_;
};

template <typename S>
void test_large_offsets() {
    test_abort abort;
    const pcm_format format{44100, 2, 3};
    large_state state;
    cache_t<S> cache(format, [&state](test_abort&) { return std::make_unique<large_file>(state); }, 0);
    constexpr std::size_t block = 1024u * 1024u;
    const std::vector<S> dummy(block / sizeof(S));
    for (std::size_t i = 0; i < 4097; ++i) cache.append(format, dummy, abort);
    const auto bytes = std::uint64_t{4097} * block;
    require(cache.size_bytes() == bytes && state.end == bytes, "Cache offset truncated at 4 GiB");
    cache.seal();
    std::array<S, 2> output{};
    require(cache.read_reversed(0, output, abort) == 1, "Wrong frame count on large cache");
    require(state.last_read == bytes - 2 * sizeof(S), "Large reverse seek calculated wrong offset");
}

template <typename S>
void test_large_total_limit() {
    using namespace foo_reverser::pcm;
    test_abort abort;
    const pcm_format format{44100, 2, 3};
    large_state state;
    const auto cap = unknown_cache_limit_bytes(default_unknown_cache_mib);
    cache_t<S> cache(format, [&state](test_abort&) { return std::make_unique<large_file>(state); },
                     0, cap);
    constexpr std::size_t block = bytes_per_mib;
    const std::vector<S> dummy(block / sizeof(S));
    for (std::uint64_t i = 0; i < cap / block; ++i) cache.append(format, dummy, abort);
    require(cache.size_bytes() == cap && state.end == cap, "8 GiB budget truncated");
    expect_exception<pcm_cache_limit_exceeded>([&] {
        cache.append(format, std::span<const S>(dummy).first(format.channels), abort);
    }, "8 GiB budget exceeded");
    require(cache.size_bytes() == cap && state.end == cap, "Writes exceeded 8 GiB cap");
    cache.seal();
    std::array<S, 2> output{};
    require(cache.read_reversed(0, output, abort) == 1, "Read at 8 GiB budget failed");
    require(state.last_read == cap - 2 * sizeof(S), "8 GiB reverse seek offset incorrect");
}

template <typename S>
void run(const char* type) {
    test_storage_paths<S>();
    test_block_boundaries<S>();
    test_invalid_and_empty<S>();
    test_failures<S>();
    test_large_offsets<S>();
    test_total_cache_limit<S>();
    test_large_total_limit<S>();
    std::cout << type << ": 7 PCM cache test groups passed (RAM, disk, boundaries, failures, >4 GiB offsets, total limit, 8 GiB cap)\n";
}

} // namespace

void run_pcm_cache_tests() {
    test_ram_cache_limit_config();
    test_unknown_cache_limit_config();
    run<float>("float32");
    run<double>("float64");
}
