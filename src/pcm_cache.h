#pragma once

#include "reverse_pcm.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <functional>
#include <limits>
#include <memory>
#include <new>
#include <span>
#include <stdexcept>
#include <utility>
#include <vector>

namespace foo_reverser::pcm {

inline constexpr std::size_t bytes_per_mib = 1024u * 1024u;
inline constexpr std::int64_t default_ram_cache_mib = 64;
// Keep the maximum representable in size_t, with a lower cap for x86.
inline constexpr std::int64_t max_ram_cache_mib = sizeof(std::size_t) <= 4 ? 1024 : 4096;
static_assert(max_ram_cache_mib <= (std::numeric_limits<std::size_t>::max)() / bytes_per_mib);

constexpr std::size_t ram_cache_limit_bytes(std::int64_t mib) noexcept {
    return static_cast<std::size_t>(std::clamp<std::int64_t>(mib, 0, max_ram_cache_mib)) * bytes_per_mib;
}

// Unlike the RAM budget, total decoded PCM can exceed size_t on x86.
inline constexpr std::int64_t default_unknown_cache_mib = 8192;
inline constexpr std::int64_t min_unknown_cache_mib = 1;
inline constexpr std::int64_t max_unknown_cache_mib = 65536;
inline constexpr std::uint64_t max_supported_pcm_bytes =
    static_cast<std::uint64_t>((std::numeric_limits<std::int64_t>::max)());
static_assert(static_cast<std::uint64_t>(max_unknown_cache_mib) <=
              max_supported_pcm_bytes / bytes_per_mib);

constexpr std::uint64_t unknown_cache_limit_bytes(std::int64_t mib) noexcept {
    return static_cast<std::uint64_t>(std::clamp(
        mib, min_unknown_cache_mib, max_unknown_cache_mib)) * bytes_per_mib;
}

struct source_cache_policy {
    bool unknown_duration;
    std::uint64_t max_pcm_bytes;
};

// Only call after validating that the source is an allowed file.
// The SDK uses zero for an unknown/infinite duration, not a negative value.
inline source_cache_policy cache_policy_for_source(double duration, std::int64_t unknown_mib,
                                                   bool http_source = false) {
    if (!std::isfinite(duration) || duration < 0) {
        throw std::invalid_argument("Reverse Player source reported an invalid duration");
    }
    if (duration == 0 || http_source) {
        return {duration == 0, unknown_cache_limit_bytes(unknown_mib)};
    }
    return {false, max_supported_pcm_bytes};
}

class pcm_cache_limit_exceeded final : public std::runtime_error {
public:
    pcm_cache_limit_exceeded()
        : std::runtime_error("Reverse Player: maximum PCM cache size for unknown-length or HTTP sources exceeded "
                             "(see Preferences > Advanced > Tools > Reverse Player)") {}
};

struct pcm_format {
    std::uint32_t sample_rate;
    std::uint32_t channels;
    std::uint32_t channel_mask;
    bool operator==(const pcm_format&) const = default;
};

// Abort must provide check(), as foobar2000's abort_callback does.
// The file implementation owns its temporary resource and must either
// transfer every requested byte or throw. Offsets are absolute and 64-bit.
template <typename Abort>
class temporary_pcm_file {
public:
    virtual ~temporary_pcm_file() = default;
    virtual void write_at(std::uint64_t offset, std::span<const std::byte>, Abort&) = 0;
    virtual void read_at(std::uint64_t offset, std::span<std::byte>, Abort&) = 0;
};

// One decode instance, one cache. Populate sequentially, then seal at EOF.
// No thread sharing: each independent decode has its own cache.
template <typename Sample, typename Abort>
class hybrid_pcm_cache {
    static_assert(std::is_same_v<Sample, float> || std::is_same_v<Sample, double>);
    static_assert(sizeof(std::size_t) <= sizeof(std::uint64_t));

public:
    using file_ptr = std::unique_ptr<temporary_pcm_file<Abort>>;
    using file_factory = std::function<file_ptr(Abort&)>;
    static constexpr std::size_t default_ram_limit = ram_cache_limit_bytes(default_ram_cache_mib);

    hybrid_pcm_cache(pcm_format format, file_factory factory,
                     std::size_t ram_limit = default_ram_limit,
                     std::uint64_t total_limit = max_supported_pcm_bytes)
        : format_(format), factory_(std::move(factory)),
          ram_limit_(static_cast<std::size_t>((std::min<std::uint64_t>)(ram_limit, total_limit))),
          total_limit_((std::min)(total_limit, max_supported_pcm_bytes)) {
        if (format_.sample_rate == 0 || format_.channels == 0 ||
            format_.channels > (std::numeric_limits<std::size_t>::max)() / sizeof(Sample) ||
            !factory_) {
            throw std::invalid_argument("Invalid PCM cache format or file factory");
        }
        frame_bytes_ = static_cast<std::size_t>(format_.channels) * sizeof(Sample);
    }

    hybrid_pcm_cache(const hybrid_pcm_cache&) = delete;
    hybrid_pcm_cache& operator=(const hybrid_pcm_cache&) = delete;
    hybrid_pcm_cache(hybrid_pcm_cache&&) = delete;
    hybrid_pcm_cache& operator=(hybrid_pcm_cache&&) = delete;

    [[nodiscard]] pcm_format format() const noexcept { return format_; }
    [[nodiscard]] std::uint64_t frame_count() const noexcept { return bytes_ / frame_bytes_; }
    [[nodiscard]] std::uint64_t size_bytes() const noexcept { return bytes_; }
    [[nodiscard]] std::size_t ram_allocated_bytes() const noexcept { return ram_allocated_; }
    [[nodiscard]] bool uses_disk() const noexcept { return static_cast<bool>(disk_); }
    [[nodiscard]] bool sealed() const noexcept { return sealed_; }

    void append(pcm_format format, std::span<const Sample> samples, Abort& abort) {
        if (sealed_) {
            throw std::logic_error("Cannot append to a sealed PCM cache");
        }
        if (format != format_) {
            throw std::invalid_argument("Audio format changed during decoding");
        }
        validate_span(samples.size());
        abort.check();
        if (samples.empty()) {
            return;
        }

        const auto data = std::as_bytes(samples);
        // Keep offsets representable even by signed 64-bit file APIs.
        if (data.size() > max_supported_pcm_bytes - bytes_) {
            throw std::length_error("PCM cache exceeds the supported file size");
        }
        // Check before allocating or writing even part of an oversized chunk.
        // A cache exactly at its limit is valid if the next decode returns EOF.
        if (data.size() > total_limit_ - bytes_) {
            throw pcm_cache_limit_exceeded();
        }
        const auto next = bytes_ + data.size();

        if (disk_) {
            // Append beyond the committed end. If a transfer fails, the
            // previously committed PCM and size remain valid.
            write_file(*disk_, bytes_, data, abort);
        } else if (next <= ram_limit_) {
            try {
                append_memory(data, static_cast<std::size_t>(next), abort);
            } catch (const std::bad_alloc&) {
                // Allocation can fail below the nominal limit (especially x86).
                spill_to_disk(data, abort);
            }
        } else {
            spill_to_disk(data, abort);
        }

        // Publish the new size only after a complete, successful transfer.
        bytes_ = next;
    }

    void seal() noexcept { sealed_ = true; }

    // Read up to destination capacity in WHOLE FRAMES from the reversed stream.
    // Position zero corresponds to the last original frame; beyond EOF gives 0.
    // A thrown error means the destination is unspecified and must be discarded.
    std::size_t read_reversed(std::uint64_t position,
                              std::span<Sample> destination, Abort& abort) const {
        if (!sealed_) {
            throw std::logic_error("Cannot read reversed PCM before sealing the cache");
        }
        validate_span(destination.size());
        abort.check();
        const auto total = frame_count();
        if (position >= total || destination.empty()) {
            return 0;
        }

        const auto requested = destination.size() / format_.channels;
        const auto count = static_cast<std::size_t>(
            std::min<std::uint64_t>(requested, total - position));
        auto samples = destination.first(count * format_.channels);
        auto data = std::as_writable_bytes(samples);
        const auto offset = (total - position - count) * frame_bytes_;

        if (disk_) {
            read_file(*disk_, offset, data, abort);
        } else {
            read_memory(static_cast<std::size_t>(offset), data, abort);
        }

        abort.check();
        reverse_frames(samples, format_.channels);
        abort.check();
        return count;
    }

private:
    // The limit counts allocated PCM bytes, not small block descriptors.
    // Fixed-size blocks avoid transient large vector reallocations.
    static constexpr std::size_t block_size = 1024u * 1024u;
    using block = std::unique_ptr<std::byte[]>;

    void validate_span(std::size_t count) const {
        if (count % format_.channels != 0 ||
            count > (std::numeric_limits<std::size_t>::max)() / sizeof(Sample)) {
            throw std::invalid_argument("PCM cache requires complete frames");
        }
    }

    static void write_file(temporary_pcm_file<Abort>& file, std::uint64_t offset,
                           std::span<const std::byte> data, Abort& abort) {
        while (!data.empty()) {
            abort.check();
            const auto part = data.first(std::min(block_size, data.size()));
            file.write_at(offset, part, abort);
            offset += part.size();
            data = data.subspan(part.size());
        }
        abort.check();
    }

    static void read_file(temporary_pcm_file<Abort>& file, std::uint64_t offset,
                          std::span<std::byte> data, Abort& abort) {
        while (!data.empty()) {
            abort.check();
            const auto part = data.first(std::min(block_size, data.size()));
            file.read_at(offset, part, abort);
            offset += part.size();
            data = data.subspan(part.size());
        }
        abort.check();
    }

    void append_memory(std::span<const std::byte> data, std::size_t target, Abort& abort) {
        // Allocate before modifying any existing bytes. In particular, a
        // failed spill can never invalidate the committed memory cache.
        while (ram_allocated_ < target) {
            abort.check();
            const auto capacity = std::min(block_size, ram_limit_ - ram_allocated_);
            auto next = std::make_unique_for_overwrite<std::byte[]>(capacity);
            blocks_.push_back(std::move(next));
            ram_allocated_ += capacity;
        }

        auto offset = static_cast<std::size_t>(bytes_);
        while (!data.empty()) {
            abort.check();
            const auto within = offset % block_size;
            const auto amount = std::min(block_size - within, data.size());
            std::memcpy(blocks_[offset / block_size].get() + within, data.data(), amount);
            offset += amount;
            data = data.subspan(amount);
        }
        abort.check();
    }

    void read_memory(std::size_t offset, std::span<std::byte> data, Abort& abort) const {
        while (!data.empty()) {
            abort.check();
            const auto within = offset % block_size;
            const auto amount = std::min(block_size - within, data.size());
            std::memcpy(data.data(), blocks_[offset / block_size].get() + within, amount);
            offset += amount;
            data = data.subspan(amount);
        }
    }

    void spill_to_disk(std::span<const std::byte> data, Abort& abort) {
        abort.check();
        auto pending = factory_(abort);
        if (!pending) {
            throw std::runtime_error("Could not create temporary PCM cache");
        }

        std::uint64_t offset = 0;
        while (offset < bytes_) {
            abort.check();
            const auto amount = static_cast<std::size_t>(
                std::min<std::uint64_t>(block_size, bytes_ - offset));
            const auto& source = blocks_[static_cast<std::size_t>(offset / block_size)];
            pending->write_at(offset, std::span<const std::byte>{source.get(), amount}, abort);
            offset += amount;
        }
        write_file(*pending, bytes_, data, abort);

        // Only switch backends after the original and new PCM are safe.
        disk_ = std::move(pending);
        std::vector<block>{}.swap(blocks_);
        ram_allocated_ = 0;
    }

    pcm_format format_;
    file_factory factory_;
    std::size_t ram_limit_;
    std::uint64_t total_limit_;
    std::size_t frame_bytes_ = 0;
    std::uint64_t bytes_ = 0;
    std::size_t ram_allocated_ = 0;
    std::vector<block> blocks_;
    file_ptr disk_;
    bool sealed_ = false;
};

} // namespace foo_reverser::pcm
