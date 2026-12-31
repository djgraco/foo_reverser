#include "sdk_pcm_cache.h"

namespace foo_reverser {
namespace {

// foobar2000 owns the temporary file implementation. We retain only its
// reference-counted handle; no user path or independent file name is involved.
// The portable cache creates this backend lazily, only when spilling to disk.
class sdk_temporary_pcm_file final : public pcm::temporary_pcm_file<abort_callback> {
public:
    explicit sdk_temporary_pcm_file(abort_callback& abort) {
        abort.check();
        filesystem::g_open_temp(file_, abort);
        if (!file_) {
            throw exception_io();
        }
        file_->ensure_seekable();
        abort.check();
    }

    void write_at(std::uint64_t offset, std::span<const std::byte> bytes,
                  abort_callback& abort) override {
        abort.check();
        file_->seek(offset, abort);
        file_->write(bytes.data(), bytes.size(), abort);
        abort.check();
    }

    void read_at(std::uint64_t offset, std::span<std::byte> bytes,
                 abort_callback& abort) override {
        abort.check();
        file_->seek(offset, abort);
        // read_object throws on a short read instead of returning partial PCM.
        file_->read_object(bytes.data(), bytes.size(), abort);
        abort.check();
    }

private:
    static_assert(sizeof(t_filesize) >= sizeof(std::uint64_t));
    file::ptr file_;
};

pcm::pcm_format checked_format(const audio_chunk::spec_t& spec) {
    if (!spec.is_valid()) {
        throw exception_io_data();
    }
    // Preserve the channel mask verbatim (do not guess a layout).
    return {spec.sampleRate, spec.chanCount, spec.chanMask};
}

std::size_t checked_sample_count(std::size_t frames, std::size_t channels) {
    constexpr auto max_samples =
        (std::numeric_limits<std::size_t>::max)() / sizeof(audio_sample);
    if (channels == 0 || frames > max_samples / channels) {
        throw exception_io_data();
    }
    return frames * channels;
}

} // namespace

sdk_pcm_cache::sdk_pcm_cache(const audio_chunk::spec_t& spec, std::size_t ram_limit,
                             std::uint64_t total_limit)
    : core_(checked_format(spec),
            [](abort_callback& abort) {
                return std::make_unique<sdk_temporary_pcm_file>(abort);
            },
            ram_limit, total_limit) {}

void sdk_pcm_cache::append(const audio_chunk& chunk, abort_callback& abort) {
    abort.check();
    const auto fmt = checked_format(chunk.get_spec());
    if (fmt != core_.format()) {
        throw exception_unexpected_audio_format_change();
    }
    const auto count = checked_sample_count(chunk.get_sample_count(), fmt.channels);
    const auto* data = chunk.get_data();
    if (count > chunk.get_data_size() || (count != 0 && data == nullptr)) {
        throw exception_io_data();
    }
    // get_data_size() is buffer capacity, not the number of valid PCM samples.
    // Only copy complete, valid frames in the SDK's native sample type.
    core_.append(fmt, std::span<const audio_sample>{data, count}, abort);
}

std::size_t sdk_pcm_cache::read_reversed(std::uint64_t position, std::size_t max_frames,
                                         audio_chunk& output, abort_callback& abort) const {
    // Don't expose the previous chunk or partially read data on EOF/failure.
    output.set_sample_count(0);
    abort.check();
    if (!core_.sealed()) {
        throw std::logic_error("Cannot read reversed PCM before sealing the cache");
    }
    const auto total = core_.frame_count();
    if (position >= total || max_frames == 0) {
        return 0;
    }

    const auto fmt = core_.format();
    const auto frames = static_cast<std::size_t>(
        std::min<std::uint64_t>(max_frames, total - position));
    const auto count = checked_sample_count(frames, fmt.channels);

    // Reuse the output allocation when possible, and fill it directly.
    output.grow_data_size(count);
    auto* data = output.get_data();
    if (data == nullptr || output.get_data_size() < count) {
        throw exception_io_data();
    }
    const auto written = core_.read_reversed(
        position, std::span<audio_sample>{data, count}, abort);

    output.set_spec({fmt.sample_rate, fmt.channels, fmt.channel_mask});
    output.set_sample_count(written);
    return written;
}

} // namespace foo_reverser
