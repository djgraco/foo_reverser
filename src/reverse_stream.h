#pragma once

#include <cmath>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <stdexcept>
#include <utility>

namespace foo_reverser {

class reverse_stream_error final : public std::runtime_error {
public:
    using std::runtime_error::runtime_error;
};

// The seek position is relative to the REVERSED stream. Round to the nearest
// frame and clamp before conversion, including on platforms where long double
// has the same precision as double.
inline std::uint64_t seek_frame(double seconds, std::uint32_t rate,
                                std::uint64_t total_frames) {
    if (!std::isfinite(seconds) || rate == 0) {
        throw reverse_stream_error("Invalid Reverse Player seek position");
    }
    if (seconds <= 0) return 0;
    const auto frame = std::round(static_cast<long double>(seconds) * rate);
    if (frame >= static_cast<long double>(total_frames)) return total_frames;
    return static_cast<std::uint64_t>(frame);
}

// Both the info reader and the metadb publisher use the exact decoded duration.
inline double decoded_duration_seconds(std::uint64_t frames, std::uint32_t rate) noexcept {
    return static_cast<double>(frames) / rate; // cache format has a validated nonzero rate
}

// Sequentially fill a native chunk cache, then expose a seekable reversed
// stream. The cache is never published before successful EOF and sealing.
// The callbacks deliberately do not depend on foobar2000 services here, so
// the same orchestration can run under the portable memory tests.
template <typename Cache, typename InputChunk>
class reverse_stream final {
public:
    static constexpr std::size_t output_frames = 4096;

    void reset() noexcept {
        cache_.reset();
        position_ = 0;
    }

    [[nodiscard]] const Cache* cache() const noexcept { return cache_.get(); }
    [[nodiscard]] bool ready() const noexcept { return cache_ != nullptr; }

    // Report only a fully prepared cache, never a partial or failed decode.
    // Pass frame count and format by value; callers must not retain the cache.
    template <typename Publish>
    void report_completed_duration(bool requested, Publish&& publish) const {
        if (requested && cache_) publish(cache_->frame_count(), cache_->format());
    }

    struct no_verify {
        template <typename Abort> void operator()(Abort&) const noexcept {}
    };

    template <typename Read, typename MakeCache, typename Abort, typename Verify = no_verify>
    void prepare(Read&& read, MakeCache&& make_cache, Abort& abort, Verify&& verify = {}) {
        reset();
        InputChunk chunk;
        std::unique_ptr<Cache> pending;
        unsigned consecutive_empty = 0;

        for (;;) {
            abort.check();
            // The producer may reuse the allocated buffer; never accidentally
            // consume the previous chunk when the source returns no frames.
            chunk.set_sample_count(0);
            if (!read(chunk, abort)) break;
            if (chunk.get_sample_count() == 0) {
                if (++consecutive_empty >= 64) {
                    throw reverse_stream_error("Source decoder returned too many empty PCM chunks");
                }
                continue;
            }

            consecutive_empty = 0;
            if (!pending) {
                pending = make_cache(chunk);
                if (!pending) {
                    throw reverse_stream_error("Could not initialize Reverse Player PCM cache");
                }
            }
            pending->append(chunk, abort);
        }

        if (!pending || pending->frame_count() == 0) {
            throw reverse_stream_error("Source decoder returned no PCM audio");
        }
        pending->seal();
        abort.check();
        verify(abort); // Source validation must finish before publication.
        abort.check();
        cache_ = std::move(pending);
    }

    template <typename OutputChunk, typename Abort>
    bool run(OutputChunk& output, Abort& abort) {
        if (!cache_) {
            throw reverse_stream_error("Reverse Player decoding is not initialized");
        }
        const auto frames = cache_->read_reversed(position_, output_frames, output, abort);
        position_ += frames;
        return frames != 0;
    }

    template <typename Abort>
    void seek(double seconds, Abort& abort) {
        abort.check();
        if (!cache_) {
            throw reverse_stream_error("Reverse Player decoding is not initialized");
        }
        position_ = seek_frame(seconds, cache_->format().sample_rate, cache_->frame_count());
    }

private:
    std::unique_ptr<Cache> cache_;
    std::uint64_t position_ = 0;
};

} // namespace foo_reverser
