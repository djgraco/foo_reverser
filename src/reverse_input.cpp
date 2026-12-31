#include "reverse_path.h"
#include "network_file.h"
#include "reverse_stream.h"
#include "sdk_pcm_cache.h"

#include <foobar2000/SDK/input_impl.h>
#include <foobar2000/SDK/file_info_impl.h>
#include <foobar2000/SDK/advconfig_impl.h>
#include <foobar2000/SDK/file_info_filter.h>
#include <foobar2000/SDK/http_client.h>
#include <foobar2000/SDK/metadb.h>
#include <foobar2000/SDK/console.h>
#include <foobar2000/SDK/threadsLite.h>

#ifdef __APPLE__
#include "macos_file.h"
#endif

namespace foo_reverser {
namespace {

constexpr GUID ram_cache_branch_guid = {
    0xaf44f350, 0xd8c2, 0x4ff1, {0x91, 0xe2, 0xc9, 0x6b, 0x32, 0xd0, 0x65, 0xb1}};
constexpr GUID ram_cache_limit_guid = {
    0x32e68321, 0xc655, 0x489f, {0xbb, 0x63, 0xf1, 0x09, 0xbe, 0xc3, 0x20, 0xd0}};
constexpr GUID unknown_cache_limit_guid = {
    0xf57bd4de, 0xb871, 0x412e, {0x85, 0xcf, 0x90, 0x47, 0xf2, 0xc0, 0x7b, 0x98}};

constexpr GUID http_download_limit_guid = {
    0xb9a37684, 0x7d35, 0x4abe, {0xaf, 0x1d, 0x93, 0x47, 0xcf, 0xcf, 0x25, 0x1a}};

advconfig_branch_factory cache_preferences_branch(
    "Reverse Player", ram_cache_branch_guid, advconfig_branch::guid_branch_tools, 0);
advconfig_signed_integer_factory ram_cache_limit_mib(
    "Maximum RAM cache size (MiB)", "foo_reverser.ram_cache_limit_mib",
    ram_cache_limit_guid, ram_cache_branch_guid, 0,
    pcm::default_ram_cache_mib, 0, pcm::max_ram_cache_mib);
advconfig_signed_integer_factory unknown_cache_limit_mib(
    "Maximum PCM cache size for unknown-length or HTTP sources (MiB)",
    "foo_reverser.unknown_cache_limit_mib", unknown_cache_limit_guid, ram_cache_branch_guid, 1,
    pcm::default_unknown_cache_mib, pcm::min_unknown_cache_mib, pcm::max_unknown_cache_mib);

advconfig_signed_integer_factory http_download_limit_mib(
    "Maximum HTTP download size (MiB)", "foo_reverser.http_download_limit_mib",
    http_download_limit_guid, ram_cache_branch_guid, 2,
    http::default_download_mib, http::min_download_mib, http::max_download_mib);

// A seekable read-only local file hint. Do not pass the HTTP URL to the decoder.
class snapshot_file : public file_readonly {
public:
    snapshot_file(file::ptr storage, std::string type)
        : storage_(std::move(storage)), type_(std::move(type)) {}
    t_size read(void* buffer, t_size bytes, abort_callback& abort) override {
        return storage_->read(buffer, bytes, abort);
    }
    t_filesize get_size(abort_callback& abort) override { return storage_->get_size(abort); }
    t_filesize get_position(abort_callback& abort) override { return storage_->get_position(abort); }
    void seek(t_filesize position, abort_callback& abort) override { storage_->seek(position, abort); }
    bool can_seek() override { return storage_->can_seek(); }
    bool get_content_type(pfc::string_base& out) override {
        if (type_.empty()) return false;
        out = type_.c_str();
        return true;
    }
    void reopen(abort_callback& abort) override { storage_->seek(0, abort); }
    bool is_remote() override { return false; }
private:
    file::ptr storage_;
    std::string type_;
};

struct http_snapshot {
    file::ptr hint;
    std::string decoder_path;
    t_filestats2 stats;
};

http_snapshot download_http(const std::string& url, std::uint64_t limit, abort_callback& abort) {
    // All network I/O occurs on the decode thread, not during playlist
    // insertion or metadata-only opening.
    if (http::playlist_path(url))
        throw http::source_error("Reverse Player: HTTP playlists are unsupported");
    auto request = http_client::get()->create_request("GET");
    request->add_header("Accept-Encoding", "identity");
    auto network = request->run(url.c_str(), abort);
    http_reply::ptr reply;
    if (!(reply &= network))
        throw http::source_error("Reverse Player: HTTP response headers unavailable");
    file_metadata_http::ptr meta;
    if (!(meta &= network->get_metadata_(abort)))
        throw http::source_error("Reverse Player: HTTP redirect destination unavailable");

    pfc::string8 value;
    http::response response;
    reply->get_status(value);
    response.status = value.c_str();
    meta->get_connected_path(value);
    response.final_url = value.c_str();
    auto header = [&](const char* name, std::string& result) {
        pfc::string8 v;
        if (!reply->get_http_header_multi(name, v)) return false;
        result = v.c_str();
        return true;
    };
    header("Content-Length", response.content_length);
    header("Content-Type", response.content_type);
    header("Content-Encoding", response.content_encoding);
    std::string ignored;
    response.transfer_encoding = header("Transfer-Encoding", ignored);
    std::string range;
    if (header("Content-Range", range)) response.content_range = std::move(range);
    response.icy = header("icy-metaint", ignored) || header("icy-name", ignored) ||
                   header("icy-br", ignored) || header("icy-url", ignored) ||
                   header("icy-genre", ignored) || header("icy-description", ignored);
    const auto size = network->get_size(abort);
    if (size != filesize_invalid) response.sdk_size = size;
    const auto expected = http::validate_response(url, response, limit);

    t_filestats2 stats;
    stats.m_size = expected;
    stats.set_remote();
    stats.set_file();
    stats.set_readonly(true);

    file::ptr temp;
    filesystem::g_open_temp(temp, abort);
    http::download_exact(expected,
        [&](void* p, std::size_t n) { return network->read(p, n, abort); },
        [&](const void* p, std::size_t n) { temp->write(p, n, abort); }, abort);
    if (temp->get_size(abort) != expected || !temp->can_seek())
        throw http::source_error("Reverse Player: incomplete or nonseekable HTTP snapshot");
    temp->seek(0, abort);
    const auto extension = http::decoder_extension(response.final_url, url, response.content_type);
    // A fixed anonymous scheme and sanitized extension cannot reopen the URL
    // or an unrelated user file. MIME is also available on the file hint.
    std::string path = "tempfile://foo_reverser_download";
    if (!extension.empty()) path += "." + extension;
    auto hint = fb2k::service_new<snapshot_file>(std::move(temp),
        std::string(http::mime_type(response.content_type)));
    return {hint, std::move(path), stats};
}

network_file::identity network_identity(const t_filestats2& stats) {
    network_file::identity result;
    if (stats.haveSize()) result.size = stats.m_size;
    if (stats.haveTimestamp()) result.modified = stats.m_timestamp;
    return result;
}

network_file::identity network_identity(file::ptr const& handle, abort_callback& abort) {
    network_file::identity result;
    const auto size = handle->get_size(abort);
    const auto modified = handle->get_timestamp(abort);
    if (size != filesize_invalid) result.size = size;
    if (modified != filetimestamp_invalid) result.modified = modified;
    return result;
}

constexpr uint32_t file_stats_flags =
    stats2_size | stats2_timestamp | stats2_fileOrFolder | stats2_remote;

bool is_folder(const t_filestats2& stats) {
    return stats.attrib_valid(t_filestats2::attr_folder) && stats.is_folder();
}

#ifdef __APPLE__
// Resolve the SDK's compact home path before inspecting the actual volume.
// /Volumes alone says nothing about network access (USB/APFS also mount there).
// Follow symlinks like the SDK's file open; never open FIFOs or device nodes.
bool macos_mounted_network(const char* path, abort_callback& abort) {
    abort.check();
    pfc::string8 native;
    if (!foobar2000_io::extract_native_path_ex(path, native))
        throw exception_io_data();
    try {
        const auto network = network_file::macos_volume_is_network(native.c_str());
        abort.check();
        return network;
    } catch (const network_file::source_error& e) {
        pfc::throw_exception_with_message<exception_io_data>(e.what());
    }
}
#endif

void apply_decoded_info(file_info& info, std::uint64_t frames, pcm::pcm_format format) {
    info.set_length(decoded_duration_seconds(frames, format.sample_rate));
    info.info_set_int("samplerate", format.sample_rate);
    info.info_set_channels_ex(format.channels, format.channel_mask);
}

// A duration hint is advisory: a failed metadata update must not discard
// playable PCM. Report failures without throwing from a main-thread callback
// (including in low-memory conditions). Never log source URLs here.
void warn_duration_hint_failed() noexcept {
    try { console::warning("Reverse Player: could not publish decoded duration to metadb"); }
    catch (...) {}
}

void publish_duration_hint(const char* virtual_path, t_uint32 subsong,
                           const file_info& source_info, const std::string& source_path,
                           const t_filestats2& stats, std::uint64_t frames,
                           pcm::pcm_format format) noexcept {
    try {
        file_info_impl info;
        info.copy(source_info);
        ensure_source_title(info, source_path, native_path_style);
        info.info_remove("MD5");
        info.info_set("reversed", "yes");
        apply_decoded_info(info, frames, format);

        // Dynamic playback info alone does not update the static length
        // used by playback_get_length() and the playlist. A normal hint can
        // be ignored for unchanged file timestamps, so force this one.
        auto handle = metadb::get()->handle_create(virtual_path, subsong);
        auto hints = metadb_hint_list_v3::create();
        hints->add_hint_forced(handle, info, stats.to_legacy(), true);
        // on_done() must run in the main thread. The SDK hint list owns its
        // metadata/handle; no decoder, cache, source file or references escape.
        fb2k::inMainThread([hints] {
            try { hints->on_done(); }
            catch (...) { warn_duration_hint_failed(); }
        });
    } catch (...) {
        warn_duration_hint_failed();
    }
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
            source_ = get_source_path(path, native_path_style);
            virtual_path_ = path;
        } catch (const std::invalid_argument& e) {
            pfc::throw_exception_with_message<exception_io_data>(e.what());
        }

        if (http::is_source(source_)) {
            http_source_ = true;
            http_decode_allowed_ = reason == input_open_decode;
            // Cached metadb information is advisory; it does not authorize
            // an HTTP download or determine its size or actual PCM duration.
            auto handle = metadb::get()->handle_create(source_.c_str(), 0);
            metadb_info_container::ptr cached;
            if (handle->get_info_ref(cached)) {
                initial_http_info_.copy(cached->info());
                initial_http_stats_ = cached->stats2_();
            }
            initial_http_stats_.set_remote();
            initial_http_stats_.set_readonly(true);
            initial_http_stats_.set_file();
            http_stats_ = initial_http_stats_;
            abort.check();
            return;
        }

        // UNC is explicitly a filesystem resource, distinct from HTTP.
        // On current SDKs attr_network without attr_remote also identifies
        // a mapped network drive. Never treat an ambiguous remote drive as
        // a network share based solely on the remote flag.
#ifdef __APPLE__
        const bool mounted_network = macos_mounted_network(source_.c_str(), abort);
        const bool fs_remote = filesystem::g_is_remote(source_.c_str());
        const auto stats = filesystem::g_get_stats2(source_.c_str(), file_stats_flags, abort);
        const auto access = network_file::classify_macos(mounted_network,
            fs_remote || (stats.attrib_valid(t_filestats2::attr_remote) && stats.is_remote()),
            stats.attrib_valid(t_filestats2::attr_network) && stats.is_set(t_filestats2::attr_network));
#else
        const bool unc = is_unc_source_path(source_);
        const bool fs_remote = filesystem::g_is_remote(source_.c_str());
        if (!unc && fs_remote) throw exception_io_object_is_remote();
        const auto stats = filesystem::g_get_stats2(source_.c_str(), file_stats_flags, abort);
        const auto access = network_file::classify(unc,
            fs_remote || (stats.attrib_valid(t_filestats2::attr_remote) && stats.is_remote()),
            stats.attrib_valid(t_filestats2::attr_network) && stats.is_set(t_filestats2::attr_network));
#endif
        if (access == network_file::access::unsupported_remote)
            throw exception_io_object_is_remote();
        if (!stats.haveSize() || is_folder(stats)) {
            pfc::throw_exception_with_message<exception_io_data>(
                "Reverse Player requires a regular file of known size");
        }

        source_open_stats_ = stats;
        if (access == network_file::access::share) {
            // Validate an actual read-only, seekable file handle. No encoded
            // file snapshot is needed for ordinary network filesystem reads.
            try {
                filesystem::g_open_read(network_handle_, source_.c_str(), abort);
                network_path_identity_ = network_identity(stats);
                network_handle_identity_ = network_identity(network_handle_, abort);
                network_file::require_file(network_handle_identity_, network_handle_->can_seek());
                network_file::check_consistent(network_path_identity_, network_handle_identity_);
                network_stats_ = stats;
            } catch (const network_file::source_error& e) {
                pfc::throw_exception_with_message<exception_io_data>(e.what());
            }
        }

        // The outer hint is for the virtual URL, never for the original file.
        // Allow other redirectors (e.g. embedded cue handling) on the real path;
        // the scheme restriction and redirect guard prevent self-recursion.
        if (reason == input_open_decode) {
            decoder_ ^= input_entry::g_open(input_decoder::class_guid, network_handle_,
                source_.c_str(), logger_, abort);
            reader_ = decoder_;
        } else {
            reader_ ^= input_entry::g_open(input_info_reader::class_guid, network_handle_,
                source_.c_str(), logger_, abort);
        }
        abort.check();
    }

    unsigned get_subsong_count() { return http_source_ ? 1u : reader_->get_subsong_count(); }
    t_uint32 get_subsong(unsigned index) {
        if (!http_source_) return reader_->get_subsong(index);
        if (index != 0) throw exception_io_data();
        return 0;
    }

    void get_info(t_uint32 subsong, file_info& info, abort_callback& abort) {
        redirect_guard guard;
        abort.check();
        if (http_source_) {
            if (subsong != 0) throw exception_io_data();
            info.copy(completed_source_info_ ? *completed_source_info_ : initial_http_info_);
        } else if (network_handle_ && completed_source_info_ && subsong == active_subsong_) {
            info.copy(*completed_source_info_);
        } else {
            reader_->get_info(subsong, info, abort);
        }

        // The virtual URL is not a useful display filename. Supply a title
        // for untagged sources without changing real tags or writing a file.
        ensure_source_title(info, source_, native_path_style);

        // A checksum of the FORWARD PCM is no longer valid for reversed PCM.
        // Keep source metadata and codec info; do not write to the source file.
        info.info_remove("MD5");
        info.info_set("reversed", "yes");

        if (const auto* cache = stream_.cache(); cache && subsong == active_subsong_) {
            apply_decoded_info(info, cache->frame_count(), cache->format());
        }
    }

    t_filestats2 get_stats2(uint32_t flags, abort_callback& abort) {
        abort.check();
        auto stats = http_source_ ? http_stats_ :
            (network_handle_ && completed_source_info_ ? network_stats_ :
             reader_->get_stats2_(source_.c_str(), flags, abort));
        // The virtual track is read-only regardless of source permissions.
        stats.set_readonly(true);
        return stats;
    }

    void decode_initialize(t_uint32 subsong, unsigned flags, abort_callback& abort) {
        // initialize() may be called repeatedly, even on a different subsong.
        stream_.reset();
        legacy_duration_pending_ = false;
        live_duration_pending_ = false;
        completed_source_info_.reset();
        if (http_source_) http_stats_ = initial_http_stats_;
        abort.check();
        redirect_guard guard;
        http_snapshot snapshot;
        input_decoder::ptr source_decoder = decoder_;
        auto source_subsong = subsong;
        auto pending_stats = initial_http_stats_;
        auto pending_network_stats = network_stats_;
        const auto pcm_limit_mib = unknown_cache_limit_mib.get();
        const auto ram_limit = pcm::ram_cache_limit_bytes(ram_cache_limit_mib.get());
        // The compressed snapshot and its decoder are local RAII objects.
        // On failure or success, only a fully prepared PCM cache can survive.
        if (http_source_) {
            if (!http_decode_allowed_ || subsong != 0) throw exception_io_data();
            try {
                snapshot = download_http(source_,
                    http::download_limit_bytes(http_download_limit_mib.get()), abort);
                pending_stats = snapshot.stats;
                source_decoder ^= input_entry::g_open(input_decoder::class_guid,
                    snapshot.hint, snapshot.decoder_path.c_str(), logger_, abort, true);
                if (source_decoder->get_subsong_count() != 1)
                    throw http::source_error("Reverse Player: HTTP source must contain one subsong");
                source_subsong = source_decoder->get_subsong(0);
            } catch (const http::source_error& e) {
                pfc::throw_exception_with_message<exception_io_data>(e.what());
            }
        }
        if (!source_decoder) throw exception_io_data();
        if (network_handle_) pending_network_stats = verify_network_file(abort);
        file_info_impl info;
        source_decoder->get_info(source_subsong, info, abort);
        // Local/network files passed open() checks; HTTP has a completed local snapshot.
        // An unknown duration is allowed, but decoding must reach EOF without
        // exceeding the independently configured total PCM budget.
        pcm::source_cache_policy policy{};
        try {
            policy = pcm::cache_policy_for_source(info.get_length(), pcm_limit_mib, http_source_);
        } catch (const std::invalid_argument& e) {
            pfc::throw_exception_with_message<exception_io_data>(e.what());
        }

        // Full sequential PCM decoding. No seeking, looping or DoP. Retain
        // relevant caller flags but do not request real-time source playback.
        constexpr unsigned forwarded = input_flag_testing_integrity |
            input_flag_no_postproc | input_flag_canonical_decode;
        // Allocate/copy the metadata before publishing any completed cache.
        std::shared_ptr<const file_info_impl> pending_info;
        if (http_source_ || network_handle_) {
            ensure_source_title(info, source_, native_path_style);
            info.info_remove("MD5");
            info.info_set("reversed", "yes");
            pending_info = std::make_shared<file_info_impl>(info);
        }
        source_decoder->initialize(source_subsong, input_flag_simpledecode | (flags & forwarded), abort);
        try {
            stream_.prepare(
                [&source_decoder](audio_chunk& chunk, abort_callback& a) {
                    return source_decoder->run(chunk, a);
                },
                [ram_limit, policy](const audio_chunk& chunk) {
                    return std::make_unique<sdk_pcm_cache>(chunk.get_spec(), ram_limit,
                                                          policy.max_pcm_bytes);
                }, abort, [&](abort_callback& a) {
                    if (network_handle_) pending_network_stats = verify_network_file(a);
                });
        } catch (const reverse_stream_error& e) {
            pfc::throw_exception_with_message<exception_io_data>(e.what());
        } catch (const pcm::pcm_cache_limit_exceeded& e) {
            pfc::throw_exception_with_message<exception_io_data>(e.what());
        }
        active_subsong_ = subsong;
        if (http_source_) http_stats_ = pending_stats;
        if (network_handle_) network_stats_ = pending_network_stats;
        completed_source_info_ = std::move(pending_info);
        legacy_duration_pending_ = policy.unknown_duration || http_source_;
        live_duration_pending_ = policy.unknown_duration || http_source_;

        // The metadata must describe the virtual location (including its
        // subsong), never the forward file. Use the actual source stats, not
        // a temporary cache timestamp. No hint on failed/cancelled preparation.
        stream_.report_completed_duration(legacy_duration_pending_,
            [&](std::uint64_t frames, pcm::pcm_format format) {
                const auto& stats = http_source_ ? http_stats_ :
                    (network_handle_ ? network_stats_ : source_open_stats_);
                publish_duration_hint(virtual_path_.c_str(), subsong, info, source_,
                                      stats, frames, format);
            });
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
        if (completed_source_info_) info.copy(*completed_source_info_);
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
            [frames = cache->frame_count(), format = cache->format(), metadata = completed_source_info_]
            (trackRef, t_filestats, file_info& info) {
                if (metadata) info.copy(*metadata);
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
    // Revalidate both path and open handle before/after sequential decoding.
    // These are change/disconnect checks, not a cryptographic content proof.
    t_filestats2 verify_network_file(abort_callback& abort) {
        try {
            abort.check();
#ifdef __APPLE__
            // Revalidate regular file and mount on both sides of decoding.
            const bool mounted_network = macos_mounted_network(source_.c_str(), abort);
#endif
            auto stats = filesystem::g_get_stats2(source_.c_str(), file_stats_flags, abort);
#ifdef __APPLE__
            if (!mounted_network && !(stats.attrib_valid(t_filestats2::attr_network) &&
                                      stats.is_set(t_filestats2::attr_network)))
                throw network_file::source_error("Reverse Player: network volume changed during preparation");
#endif
            if (is_folder(stats)) throw network_file::source_error("Reverse Player: network file became a folder");
            const auto path_info = network_identity(stats);
            const auto handle_info = network_identity(network_handle_, abort);
            network_file::require_file(handle_info, network_handle_->can_seek());
            network_file::check_unchanged(network_path_identity_, path_info);
            network_file::check_unchanged(network_handle_identity_, handle_info);
            network_file::check_consistent(path_info, handle_info);
            abort.check();
            stats.set_local_network();
            stats.set_readonly(true);
            return stats;
        } catch (const network_file::source_error& e) {
            pfc::throw_exception_with_message<exception_io_data>(e.what());
        }
    }

    std::string source_, virtual_path_;
    t_filestats2 source_open_stats_;
    file::ptr network_handle_;
    network_file::identity network_path_identity_, network_handle_identity_;
    t_filestats2 network_stats_;
    bool http_source_ = false, http_decode_allowed_ = false;
    file_info_impl initial_http_info_;
    t_filestats2 initial_http_stats_, http_stats_;
    std::shared_ptr<const file_info_impl> completed_source_info_;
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
