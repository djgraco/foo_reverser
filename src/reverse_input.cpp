#include "reverse_path.h"
#include "reverse_stream.h"
#include "sdk_pcm_cache.h"

#include <foobar2000/SDK/input_impl.h>
#include <foobar2000/SDK/file_info_impl.h>
#include <foobar2000/SDK/advconfig_impl.h>
#include <foobar2000/SDK/file_info_filter.h>

namespace foo_reverser {
namespace {

constexpr GUID ram_cache_branch_guid = {
    0xaf44f350, 0xd8c2, 0x4ff1, {0x91, 0xe2, 0xc9, 0x6b, 0x32, 0xd0, 0x65, 0xb1}};
constexpr GUID ram_cache_limit_guid = {
    0x32e68321, 0xc655, 0x489f, {0xbb, 0x63, 0xf1, 0x09, 0xbe, 0xc3, 0x20, 0xd0}};
constexpr GUID unknown_cache_limit_guid = {
    0xf57bd4de, 0xb871, 0x412e, {0x85, 0xcf, 0x90, 0x47, 0xf2, 0xc0, 0x7b, 0x98}};

advconfig_branch_factory cache_preferences_branch(
    "Reverse Player", ram_cache_branch_guid, advconfig_branch::guid_branch_tools, 0);
advconfig_signed_integer_factory ram_cache_limit_mib(
    "Maximum RAM cache size (MiB)", "foo_reverser.ram_cache_limit_mib",
    ram_cache_limit_guid, ram_cache_branch_guid, 0,
    pcm::default_ram_cache_mib, 0, pcm::max_ram_cache_mib);
advconfig_signed_integer_factory unknown_cache_limit_mib(
    "Maximum PCM cache size for unknown-length sources (MiB)",
    "foo_reverser.unknown_cache_limit_mib", unknown_cache_limit_guid, ram_cache_branch_guid, 1,
    pcm::default_unknown_cache_mib, pcm::min_unknown_cache_mib, pcm::max_unknown_cache_mib);

void apply_decoded_info(file_info& info, std::uint64_t frames, pcm::pcm_format format) {
    info.set_length(static_cast<double>(frames) / format.sample_rate);
    info.info_set_int("samplerate", format.sample_rate);
    info.info_set_channels_ex(format.channels, format.channel_mask);
}

// We only claim our own scheme. Keep source decoder selection under
// foobar2000's input manager (including user-configured priorities).
// Guard against an indirect same-thread redirect back into our input.
class redirect_guard final {
public:
    redirect_guard() {
        if (active_) {
            pfc::throw_exception_with_message<exception_io_data>(
                "Nested Reverse Player decoding is not supported");
        }
        active_ = true;
    }
    ~redirect_guard() { active_ = false; }
    redirect_guard(const redirect_guard&) = delete;
    redirect_guard& operator=(const redirect_guard&) = delete;

private:
    static inline thread_local bool active_ = false;
};

class reverse_input : public input_stubs {
public:
    static bool g_is_our_path(const char* path, const char*) {
        return path != nullptr && is_reverse_path(path);
    }

    static bool g_is_our_content_type(const char*) { return false; }
    static const char* g_get_name() { return "Reverse Player"; }
    static GUID g_get_guid() {
        return {0x19acd319, 0x7fd8, 0x4326, {0x99, 0x11, 0xd1, 0xb3, 0xe0, 0x8d, 0x13, 0xac}};
    }

    void set_logger(event_logger::ptr logger) { logger_ = std::move(logger); }

    void open(file::ptr /*virtual_hint*/, const char* path, t_input_open_reason reason,
              abort_callback& abort) {
        abort.check();
        if (reason == input_open_info_write) {
            throw exception_tagging_unsupported();
        }

        redirect_guard guard;
        try {
            source_ = get_source_path(path);
        } catch (const std::invalid_argument& e) {
            pfc::throw_exception_with_message<exception_io_data>(e.what());
        }

        // Reject non-files and network sources before attempting full decode.
        if (filesystem::g_is_remote(source_.c_str())) {
            throw exception_io_object_is_remote();
        }
        const auto stats = filesystem::g_get_stats2(source_.c_str(),
            stats2_size | stats2_fileOrFolder | stats2_remote, abort);
        if ((stats.attrib_valid(t_filestats2::attr_remote) && stats.is_remote()) ||
            (stats.attrib_valid(t_filestats2::attr_network) &&
             stats.is_set(t_filestats2::attr_network))) {
            throw exception_io_object_is_remote();
        }
        if (!stats.haveSize() ||
            (stats.attrib_valid(t_filestats2::attr_folder) && stats.is_folder())) {
            pfc::throw_exception_with_message<exception_io_data>(
                "Reverse Player requires a regular local file");
        }

        // The outer hint is for the virtual URL, never for the original file.
        // Allow other redirectors (e.g. embedded cue handling) on the real path;
        // the scheme restriction and redirect guard prevent self-recursion.
        if (reason == input_open_decode) {
            decoder_ ^= input_entry::g_open(input_decoder::class_guid, nullptr,
                source_.c_str(), logger_, abort);
            reader_ = decoder_;
        } else {
            reader_ ^= input_entry::g_open(input_info_reader::class_guid, nullptr,
                source_.c_str(), logger_, abort);
        }
        abort.check();
    }

    unsigned get_subsong_count() { return reader_->get_subsong_count(); }
    t_uint32 get_subsong(unsigned index) { return reader_->get_subsong(index); }

    void get_info(t_uint32 subsong, file_info& info, abort_callback& abort) {
        redirect_guard guard;
        reader_->get_info(subsong, info, abort);

        // The virtual URL is not a useful display filename. Supply a title
        // for untagged sources without changing real tags or writing a file.
        ensure_source_title(info, source_);

        // A checksum of the FORWARD PCM is no longer valid for reversed PCM.
        // Keep source metadata and codec info; do not write to the source file.
        info.info_remove("MD5");
        info.info_set("reversed", "yes");

        if (const auto* cache = stream_.cache(); cache && subsong == active_subsong_) {
            apply_decoded_info(info, cache->frame_count(), cache->format());
        }
    }

    t_filestats2 get_stats2(uint32_t flags, abort_callback& abort) {
        auto stats = reader_->get_stats2_(source_.c_str(), flags, abort);
        // The virtual track is read-only regardless of source permissions.
        stats.set_readonly(true);
        return stats;
    }

    void decode_initialize(t_uint32 subsong, unsigned flags, abort_callback& abort) {
        // initialize() may be called repeatedly, even on a different subsong.
        stream_.reset();
        legacy_duration_pending_ = false;
        live_duration_pending_ = false;
        abort.check();
        if (!decoder_) {
            throw exception_io_data();
        }
        redirect_guard guard;
        file_info_impl info;
        decoder_->get_info(subsong, info, abort);
        // The source has already passed the local-file checks in open().
        // An unknown duration is allowed, but decoding must reach EOF without
        // exceeding the independently configured total PCM budget.
        pcm::source_cache_policy policy{};
        try {
            policy = pcm::cache_policy_for_source(info.get_length(), unknown_cache_limit_mib.get());
        } catch (const std::invalid_argument& e) {
            pfc::throw_exception_with_message<exception_io_data>(e.what());
        }

        // Full sequential PCM decoding. No seeking, looping or DoP. Retain
        // relevant caller flags but do not request real-time source playback.
        constexpr unsigned forwarded = input_flag_testing_integrity |
            input_flag_no_postproc | input_flag_canonical_decode;
        // Snapshot the preference once per decode, including worker-thread
        // decodes. The SDK's configStore permits reads at any time.
        const auto ram_limit = pcm::ram_cache_limit_bytes(ram_cache_limit_mib.get());
        decoder_->initialize(subsong, input_flag_simpledecode | (flags & forwarded), abort);
        try {
            stream_.prepare(
                [this](audio_chunk& chunk, abort_callback& a) {
                    return decoder_->run(chunk, a);
                },
                [ram_limit, policy](const audio_chunk& chunk) {
                    return std::make_unique<sdk_pcm_cache>(chunk.get_spec(), ram_limit,
                                                          policy.max_pcm_bytes);
                }, abort);
        } catch (const reverse_stream_error& e) {
            pfc::throw_exception_with_message<exception_io_data>(e.what());
        } catch (const pcm::pcm_cache_limit_exceeded& e) {
            pfc::throw_exception_with_message<exception_io_data>(e.what());
        }
        active_subsong_ = subsong;
        legacy_duration_pending_ = policy.unknown_duration;
        live_duration_pending_ = policy.unknown_duration;
    }

    bool decode_run(audio_chunk& chunk, abort_callback& abort) {
        try {
            return stream_.run(chunk, abort);
        } catch (const reverse_stream_error& e) {
            pfc::throw_exception_with_message<exception_io_data>(e.what());
        }
    }

    void decode_seek(double seconds, abort_callback& abort) {
        try {
            stream_.seek(seconds, abort);
        } catch (const reverse_stream_error& e) {
            pfc::throw_exception_with_message<exception_io_data>(e.what());
        }
    }

    bool decode_can_seek() { return stream_.ready(); }

    // Older foobar2000 versions use get_dynamic_info(); 2.25+ can consume
    // poll_live_info() instead. Both are advisory playback info mechanisms.
    // Do not write tags or publish anything from an incomplete decode.
    bool decode_get_dynamic_info(file_info& info, double& timestamp_delta) {
        const auto* cache = stream_.cache();
        if (!legacy_duration_pending_ || !cache) return false;
        apply_decoded_info(info, cache->frame_count(), cache->format());
        timestamp_delta = 0;
        legacy_duration_pending_ = false;
        return true;
    }

    void decode_poll_live_info(pfc::list_base_t<input_live_info_t>& ret, abort_callback& abort) {
        const auto* cache = stream_.cache();
        if (!live_duration_pending_ || !cache) return;
        abort.check();
        // The filter can outlive the decoder. Capture only the immutable
        // decoded information, never the cache pointer or this instance.
        input_live_info_t event;
        event.scope = input_live_info_t::scope_info;
        event.payload = file_info_filter::create(
            [frames = cache->frame_count(), format = cache->format()]
            (trackRef, t_filestats, file_info& info) {
                apply_decoded_info(info, frames, format);
                return true;
            });
        abort.check();
        ret.add_item(event);
        live_duration_pending_ = false;
    }

    void retag_set_info(t_uint32, const file_info&, abort_callback&) {
        throw exception_tagging_unsupported();
    }
    void retag_commit(abort_callback&) { throw exception_tagging_unsupported(); }
    void remove_tags(abort_callback&) { throw exception_tagging_unsupported(); }

private:
    std::string source_;
    event_logger::ptr logger_;
    input_info_reader::ptr reader_;
    input_decoder::ptr decoder_;
    reverse_stream<sdk_pcm_cache, audio_chunk_impl> stream_;
    t_uint32 active_subsong_ = 0;
    bool legacy_duration_pending_ = false;
    bool live_duration_pending_ = false;
};

static input_factory_t<reverse_input, input_entry::flag_redirect> reverse_input_factory;

} // namespace
} // namespace foo_reverser
