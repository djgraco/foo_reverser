#include "../src/reverse_pcm.h"

#include <array>
#include <cstdint>
#include <cstring>
#include <exception>
#include <iostream>
#include <limits>
#include <span>
#include <stdexcept>
#include <string>
#include <type_traits>
#include <vector>

namespace {

using foo_reverser::pcm::reverse_frames;

void require(bool condition, const char* message) {
    if (!condition) {
        throw std::runtime_error(message);
    }
}

template <typename Sample>
using Bits = std::conditional_t<std::is_same_v<Sample, float>, std::uint32_t, std::uint64_t>;

template <typename Sample>
std::vector<Sample> samples_from_bits(const std::vector<Bits<Sample>>& bits) {
    static_assert(sizeof(Sample) == sizeof(Bits<Sample>));
    static_assert(std::numeric_limits<Sample>::is_iec559);
    std::vector<Sample> samples(bits.size());
    if (!bits.empty()) {
        std::memcpy(samples.data(), bits.data(), bits.size() * sizeof(Sample));
    }
    return samples;
}

template <typename Sample>
bool equal_bits(const std::vector<Sample>& samples, const std::vector<Bits<Sample>>& bits) {
    return samples.size() == bits.size() &&
           (bits.empty() ||
            std::memcmp(samples.data(), bits.data(), bits.size() * sizeof(Sample)) == 0);
}

template <typename Sample>
void check_reverse(const std::vector<Bits<Sample>>& source, std::size_t channels) {
    require(channels > 0 && source.size() % channels == 0, "Invalid test fixture");
    auto samples = samples_from_bits<Sample>(source);
    std::vector<Bits<Sample>> expected(source.size());

    // Reference result: independently index each scalar in the reversed
    // output, preserving its original channel within the source frame.
    const std::size_t frames = source.size() / channels;
    for (std::size_t i = 0; i < source.size(); ++i) {
        const auto source_index = (frames - 1 - i / channels) * channels + i % channels;
        expected[i] = source[source_index];
    }

    reverse_frames(std::span<Sample>{samples}, channels);
    require(equal_bits(samples, expected), "Incorrect reversed PCM or modified sample bits");

    reverse_frames(std::span<Sample>{samples}, channels);
    require(equal_bits(samples, source), "Double reverse did not restore the original PCM");
}

template <typename Sample>
std::array<Bits<Sample>, 12> special_patterns() {
    if constexpr (std::is_same_v<Sample, float>) {
        return {0x00000000u, 0x80000000u, 0x3f800000u, 0xbfa00000u,
                0x40000000u, 0x00000001u, 0x80000001u, 0x7f800000u,
                0xff800000u, 0x7fc01234u, 0x7f801234u, 0xffc05678u};
    } else {
        return {0x0000000000000000ull, 0x8000000000000000ull,
                0x3ff0000000000000ull, 0xbff4000000000000ull,
                0x4000000000000000ull, 0x0000000000000001ull,
                0x8000000000000001ull, 0x7ff0000000000000ull,
                0xfff0000000000000ull, 0x7ff8000000001234ull,
                0x7ff0000000001234ull, 0xfff8000000005678ull};
    }
}

template <typename Sample>
std::size_t run_valid_cases() {
    using U = Bits<Sample>;
    std::size_t cases = 0;
    for (const std::size_t channels : {1u, 2u, 3u, 6u, 8u}) {
        for (const std::size_t frames : {0u, 1u, 2u, 3u, 4u, 5u, 17u, 32767u, 32768u, 32769u}) {
            std::vector<U> bits(frames * channels);
            U state = static_cast<U>(0x12345678u);
            for (auto& sample : bits) {
                // Deterministic varied bit patterns, not audio arithmetic.
                state ^= static_cast<U>(state << 13);
                state ^= static_cast<U>(state >> 17);
                state ^= static_cast<U>(state << 5);
                sample = state;
            }
            check_reverse<Sample>(bits, channels);
            ++cases;
        }

        // Include all special IEEE values while retaining whole frames.
        const auto patterns = special_patterns<Sample>();
        std::vector<U> special;
        for (std::size_t i = 0; i < patterns.size() * channels; ++i) {
            special.push_back(patterns[i % patterns.size()]);
        }
        check_reverse<Sample>(special, channels);
        ++cases;
    }
    return cases;
}

template <typename Sample>
void expect_invalid(const std::vector<Bits<Sample>>& bits, std::size_t channels) {
    auto samples = samples_from_bits<Sample>(bits);
    bool rejected = false;
    try {
        reverse_frames(std::span<Sample>{samples}, channels);
    } catch (const std::invalid_argument&) {
        rejected = true;
    }
    require(rejected, "Invalid frame layout was accepted");
    require(equal_bits(samples, bits), "Invalid input was modified before rejection");
}

template <typename Sample>
std::size_t run_invalid_cases() {
    expect_invalid<Sample>({}, 0);
    expect_invalid<Sample>({1, 2}, 0);
    expect_invalid<Sample>({1, 2, 3}, 2);
    expect_invalid<Sample>({1, 2, 3, 4}, 6);
    return 4;
}

template <typename Sample>
void run_tests(const char* type_name) {
    const auto valid = run_valid_cases<Sample>();
    const auto invalid = run_invalid_cases<Sample>();
    std::cout << type_name << ": " << valid << " valid and " << invalid
              << " invalid-layout cases passed\n";
}

} // namespace

void run_pcm_cache_tests();
void run_reverse_stream_tests();

int main() {
    try {
        run_tests<float>("float32");
        run_tests<double>("float64");
        run_pcm_cache_tests();
        run_reverse_stream_tests();
        return 0;
    } catch (const std::exception& e) {
        std::cerr << "PCM reversal test failed: " << e.what() << '\n';
        return 1;
    }
}
