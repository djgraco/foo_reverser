#pragma once

#include "pcm_cache.h"

#include <foobar2000/SDK/foobar2000-lite.h>
#include <foobar2000/SDK/audio_chunk.h>

namespace foo_reverser {

// Bridge between native foobar2000 PCM chunks and the portable hybrid cache.
// Each instance owns its cache, including any SDK temporary-file reference.
class sdk_pcm_cache final {
    using core_type = pcm::hybrid_pcm_cache<audio_sample, abort_callback>;

public:
    explicit sdk_pcm_cache(const audio_chunk::spec_t& spec,
                           std::size_t ram_limit = core_type::default_ram_limit,
                           std::uint64_t total_limit = pcm::max_supported_pcm_bytes);

    void append(const audio_chunk& chunk, abort_callback& abort);
    void seal() noexcept { core_.seal(); }

    [[nodiscard]] pcm::pcm_format format() const noexcept { return core_.format(); }
    [[nodiscard]] std::uint64_t frame_count() const noexcept { return core_.frame_count(); }
    [[nodiscard]] bool uses_disk() const noexcept { return core_.uses_disk(); }

    // Position and max_frames are in frames of the reversed stream, not
    // individual channel samples. Returns zero at EOF. On failure the
    // output chunk has zero valid frames and must not be used.
    std::size_t read_reversed(std::uint64_t position, std::size_t max_frames,
                              audio_chunk& output, abort_callback& abort) const;

private:
    core_type core_;
};

} // namespace foo_reverser
