#pragma once

#include <cstddef>
#include <cstring>
#include <span>
#include <stdexcept>
#include <type_traits>

namespace foo_reverser::pcm {

// Samples are interleaved scalars (not frames). Reverse in place, keeping
// channel order and every sample's object representation intact.
//
// There is no floating-point arithmetic, format conversion, or allocation.
// An empty buffer is valid; zero channels or incomplete frames are not.
template <typename Sample>
void reverse_frames(std::span<Sample> samples, std::size_t channels) {
    static_assert(std::is_same_v<Sample, float> || std::is_same_v<Sample, double>,
                  "Use the SDK's float or double sample type");

    if (channels == 0 || samples.size() % channels != 0) {
        throw std::invalid_argument("PCM buffer does not contain whole frames");
    }

    const auto frames = samples.size() / channels;
    for (std::size_t left = 0; left < frames / 2; ++left) {
        const auto right = frames - 1 - left;
        auto* first = samples.data() + left * channels;
        auto* last = samples.data() + right * channels;

        for (std::size_t channel = 0; channel < channels; ++channel) {
            // Copy bytes, not floating-point values; this preserves signed zero,
            // subnormal values, infinities and even NaN payloads bit for bit.
            std::byte temp[sizeof(Sample)];
            std::memcpy(temp, first + channel, sizeof temp);
            std::memcpy(first + channel, last + channel, sizeof temp);
            std::memcpy(last + channel, temp, sizeof temp);
        }
    }
}

} // namespace foo_reverser::pcm
