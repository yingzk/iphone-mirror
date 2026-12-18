// SPDX-License-Identifier: GPL-3.0-or-later
module;

#include <openssl/sha.h>

module uxplay_pasteboard;

import std;
import uxplay_status;
import uxplay_log;
import uxplay_byte_stream;
import uxplay_property_list;
import uxplay_lockdown;
import uxplay_remote_xpc;
import uxplay_core_device;

// The wire formats here follow what the pymobiledevice3 project found out about
// Apple's CoreDevice pasteboard and notification proxy services
// (https://github.com/doronz88/pymobiledevice3, GPL-3.0).
namespace uxplay
{
    namespace
    {
        constexpr std::string_view general_pasteboard = "general";
        constexpr std::string_view command_pull = "PULL";
        constexpr std::string_view command_set = "SET";
        constexpr std::string_view policy_promise_secondary = "promiseSecondary";
        constexpr std::string_view policy_all_promised = "allPromised";

        constexpr std::string_view uti_utf8_plain_text = "public.utf8-plain-text";
        constexpr std::string_view uti_plain_text = "public.plain-text";
        constexpr std::string_view uti_text = "public.text";
        constexpr std::string_view uti_web_archive = "com.apple.webarchive";

        struct image_type_entry
        {
            std::string_view uti;
            std::string_view mime;
        };

        // Preferred order when extracting an image from a snapshot (lossless first).
        constexpr std::array image_types{
            image_type_entry{"public.png", "image/png"},
            image_type_entry{"public.jpeg", "image/jpeg"},
            image_type_entry{"public.heic", "image/heic"},
            image_type_entry{"public.tiff", "image/tiff"},
            image_type_entry{"com.compuserve.gif", "image/gif"},
            image_type_entry{"org.webmproject.webp", "image/webp"},
        };

        constexpr std::array text_utis{uti_utf8_plain_text, uti_plain_text, uti_text};

        constexpr std::size_t max_text_bytes = 8 * 1024 * 1024;
        constexpr std::size_t max_image_bytes = 32 * 1024 * 1024;
        constexpr std::size_t max_own_changes = 16;

        constexpr auto pull_patience = std::chrono::seconds{8};
        constexpr auto set_reply_patience = std::chrono::seconds{15};
        constexpr auto poll_slice = std::chrono::milliseconds{250};
        constexpr auto reconnect_delay = std::chrono::seconds{2};
        constexpr auto echo_window = std::chrono::seconds{4};
        constexpr auto pending_set_wait = std::chrono::milliseconds{600};

        using digest_bytes = std::array<std::uint8_t, SHA256_DIGEST_LENGTH>;

        [[nodiscard]] digest_bytes sha256_of(std::span<std::uint8_t const> bytes)
        {
            digest_bytes out{};
            SHA256(bytes.empty() ? reinterpret_cast<unsigned char const *>("") : bytes.data(), bytes.size(), out.data());
            return out;
        }

        [[nodiscard]] digest_bytes sha256_of(std::string_view text)
        {
            return sha256_of(std::span{reinterpret_cast<std::uint8_t const *>(text.data()), text.size()});
        }

        // Canonical key for metadata.nonce regardless of its XPC representation.
        [[nodiscard]] std::string nonce_key(xpc_value const &value)
        {
            switch (value.type)
            {
            case xpc_value::kind::text:
                return value.text;
            case xpc_value::kind::uuid:
            case xpc_value::kind::data:
            {
                std::string hex;
                hex.reserve(value.bytes.size() * 2);
                for (std::uint8_t const byte : value.bytes)
                {
                    std::format_to(std::back_inserter(hex), "{:02x}", byte);
                }
                return hex;
            }
            case xpc_value::kind::signed_number:
            case xpc_value::kind::unsigned_number:
                return std::format("{}", value.number);
            default:
                return {};
            }
        }

        [[nodiscard]] pasteboard_change_id extract_change_id(xpc_value const &reply)
        {
            xpc_value const *const pasteboard = reply.find("pasteboard");
            if (pasteboard == nullptr || pasteboard->type != xpc_value::kind::dictionary)
            {
                return {};
            }
            xpc_value const *const metadata = pasteboard->find("metadata");
            if (metadata == nullptr || metadata->type != xpc_value::kind::dictionary)
            {
                return {};
            }
            xpc_value const *const count = metadata->find("changeCount");
            xpc_value const *const nonce = metadata->find("nonce");
            if (count == nullptr && nonce == nullptr)
            {
                return {};
            }
            pasteboard_change_id id;
            id.valid = true;
            if (nonce != nullptr)
            {
                id.nonce = nonce_key(*nonce);
            }
            if (count != nullptr)
            {
                id.change_count = count->as_unsigned().value_or(count->number);
            }
            return id;
        }

        [[nodiscard]] std::optional<std::span<std::uint8_t const>> inline_data(xpc_value const &data_map,
                                                                               std::string_view uti)
        {
            xpc_value const *const datum = data_map.find(uti);
            if (datum == nullptr || datum->type != xpc_value::kind::dictionary)
            {
                return std::nullopt;
            }
            xpc_value const *const raw = datum->find("data");
            if (raw == nullptr || raw->type != xpc_value::kind::data || raw->bytes.empty())
            {
                return std::nullopt;
            }
            return std::span<std::uint8_t const>{raw->bytes};
        }

        // First image subresource of a WebKit webarchive (Notes / Safari rich copy).
        [[nodiscard]] std::optional<std::pair<std::string, std::vector<std::uint8_t>>> web_archive_image(
            std::span<std::uint8_t const> archive)
        {
            outcome<property_list> const parsed = property_list::parse(archive);
            if (!parsed)
            {
                return std::nullopt;
            }
            property_node const resources = parsed->root().item("WebSubresources");
            if (!resources.present())
            {
                return std::nullopt;
            }
            std::size_t const count = resources.size();
            for (std::size_t index = 0; index < count; ++index)
            {
                property_node const resource = resources.element(index);
                std::optional<std::string> const mime = resource.item("WebResourceMIMEType").text();
                if (!mime)
                {
                    continue;
                }
                auto const match = std::ranges::find(image_types, std::string_view{*mime}, &image_type_entry::mime);
                if (match == image_types.end())
                {
                    continue;
                }
                std::optional<std::vector<std::uint8_t>> bytes = resource.item("WebResourceData").data();
                if (bytes && !bytes->empty() && bytes->size() <= max_image_bytes)
                {
                    return std::pair{std::string{match->uti}, std::move(*bytes)};
                }
            }
            return std::nullopt;
        }

        // True when UTF-8 text is only whitespace and/or U+FFFC (object replacement
        // character, used as the plain-text stand-in for an inline image).
        [[nodiscard]] bool is_image_placeholder_text(std::string_view text)
        {
            std::size_t pos = 0;
            while (pos < text.size())
            {
                unsigned char const ch = static_cast<unsigned char>(text[pos]);
                if (ch == ' ' || ch == '\t' || ch == '\r' || ch == '\n')
                {
                    ++pos;
                    continue;
                }
                if (pos + 2 < text.size() && ch == 0xEF && static_cast<unsigned char>(text[pos + 1]) == 0xBF &&
                    static_cast<unsigned char>(text[pos + 2]) == 0xBC)
                {
                    pos += 3;
                    continue;
                }
                return false;
            }
            return true;
        }

        [[nodiscard]] std::optional<std::string> extract_text(xpc_value const &items)
        {
            for (xpc_value const &item : items.items)
            {
                xpc_value const *const data_map = item.find("data");
                if (data_map == nullptr || data_map->type != xpc_value::kind::dictionary)
                {
                    continue;
                }
                for (std::string_view const uti : text_utis)
                {
                    xpc_value const *const datum = data_map->find(uti);
                    if (datum == nullptr || datum->type != xpc_value::kind::dictionary)
                    {
                        continue;
                    }
                    xpc_value const *const raw = datum->find("data");
                    if (raw == nullptr)
                    {
                        continue;
                    }
                    if (raw->type == xpc_value::kind::data && !raw->bytes.empty() && raw->bytes.size() <= max_text_bytes)
                    {
                        return std::string{reinterpret_cast<char const *>(raw->bytes.data()), raw->bytes.size()};
                    }
                    if (raw->type == xpc_value::kind::text && !raw->text.empty() && raw->text.size() <= max_text_bytes)
                    {
                        return raw->text;
                    }
                }
            }
            return std::nullopt;
        }

        [[nodiscard]] std::optional<std::pair<std::string, std::vector<std::uint8_t>>> extract_image(
            xpc_value const &items)
        {
            for (xpc_value const &item : items.items)
            {
                xpc_value const *const data_map = item.find("data");
                if (data_map == nullptr || data_map->type != xpc_value::kind::dictionary)
                {
                    continue;
                }
                for (image_type_entry const &entry : image_types)
                {
                    if (auto const bytes = inline_data(*data_map, entry.uti); bytes && bytes->size() <= max_image_bytes)
                    {
                        return std::pair{std::string{entry.uti},
                                         std::vector<std::uint8_t>{bytes->begin(), bytes->end()}};
                    }
                }
            }
            for (xpc_value const &item : items.items)
            {
                xpc_value const *const data_map = item.find("data");
                if (data_map == nullptr || data_map->type != xpc_value::kind::dictionary)
                {
                    continue;
                }
                if (auto const archive = inline_data(*data_map, uti_web_archive); archive)
                {
                    if (auto found = web_archive_image(*archive); found)
                    {
                        return found;
                    }
                }
            }
            return std::nullopt;
        }

        [[nodiscard]] xpc_value wrapped_data(std::span<std::uint8_t const> bytes)
        {
            xpc_value datum = xpc_value::of_dictionary();
            datum.set("data", xpc_value::of_data(bytes));
            return datum;
        }

        [[nodiscard]] xpc_value build_set_envelope(std::string_view pasteboard_name, xpc_value item)
        {
            xpc_value request = xpc_value::of_dictionary();
            request.set("command", xpc_value::of_text(command_set));
            request.set("pasteboardName", xpc_value::of_text(pasteboard_name));
            request.set("items", xpc_value::of_array({std::move(item)}));
            request.set("sourceMetadata", xpc_value{}); // XPC null
            return request;
        }
    }

    xpc_value build_pasteboard_pull_request(std::string_view policy_name, std::string_view pasteboard_name)
    {
        xpc_value policy = xpc_value::of_dictionary();
        policy.set(policy_name, xpc_value::of_dictionary());
        xpc_value request = xpc_value::of_dictionary();
        request.set("command", xpc_value::of_text(command_pull));
        request.set("pasteboardName", xpc_value::of_text(pasteboard_name));
        request.set("dataPolicy", std::move(policy));
        return request;
    }

    xpc_value build_pasteboard_set_text_request(std::string_view utf8, std::string_view pasteboard_name)
    {
        std::span<std::uint8_t const> const bytes{reinterpret_cast<std::uint8_t const *>(utf8.data()), utf8.size()};
        std::vector<xpc_value> types;
        types.reserve(text_utis.size());
        xpc_value data_map = xpc_value::of_dictionary();
        for (std::string_view const uti : text_utis)
        {
            types.push_back(xpc_value::of_text(uti));
            data_map.set(uti, wrapped_data(bytes));
        }
        xpc_value item = xpc_value::of_dictionary();
        item.set("types", xpc_value::of_array(std::move(types)));
        item.set("data", std::move(data_map));
        return build_set_envelope(pasteboard_name, std::move(item));
    }

    xpc_value build_pasteboard_set_image_request(std::span<std::uint8_t const> bytes, std::string_view uti,
                                                 std::string_view pasteboard_name)
    {
        xpc_value data_map = xpc_value::of_dictionary();
        data_map.set(uti, wrapped_data(bytes));
        xpc_value item = xpc_value::of_dictionary();
        item.set("types", xpc_value::of_array({xpc_value::of_text(uti)}));
        item.set("data", std::move(data_map));
        return build_set_envelope(pasteboard_name, std::move(item));
    }

    pasteboard_snapshot parse_pasteboard_snapshot(xpc_value const &reply)
    {
        pasteboard_snapshot snapshot;
        snapshot.change = extract_change_id(reply);
        xpc_value const *body = reply.find("pasteboard");
        if (body == nullptr || body->type != xpc_value::kind::dictionary)
        {
            body = &reply;
        }
        xpc_value const *const items = body->find("items");
        if (items == nullptr || items->type != xpc_value::kind::array)
        {
            return snapshot;
        }
        snapshot.content.text = extract_text(*items);
        if (auto image = extract_image(*items); image)
        {
            snapshot.content.image_uti = std::move(image->first);
            snapshot.content.image = std::move(image->second);
            if (snapshot.content.text && is_image_placeholder_text(*snapshot.content.text))
            {
                snapshot.content.text.reset();
            }
        }
        return snapshot;
    }

    outcome<pasteboard_snapshot> pull_pasteboard(service_directory &directory, std::string_view policy_name)
    {
        outcome<std::unique_ptr<remote_xpc_connection>> connection = directory.connect(pasteboard_service_name);
        if (!connection)
        {
            return std::unexpected(connection.error());
        }
        xpc_value const request = build_pasteboard_pull_request(policy_name, general_pasteboard);
        outcome<xpc_value> const reply = (*connection)->request(request, pull_patience);
        if (!reply)
        {
            return std::unexpected(reply.error());
        }
        return parse_pasteboard_snapshot(*reply);
    }

    outcome<pasteboard_change_id> set_pasteboard_text(service_directory &directory, std::string_view utf8)
    {
        if (utf8.size() > max_text_bytes)
        {
            return std::unexpected(make_failure("pasteboard", 0, "text is too large for the pasteboard"));
        }
        outcome<std::unique_ptr<remote_xpc_connection>> connection = directory.connect(pasteboard_service_name);
        if (!connection)
        {
            return std::unexpected(connection.error());
        }
        xpc_value const request = build_pasteboard_set_text_request(utf8, general_pasteboard);
        outcome<xpc_value> const reply = (*connection)->request(request, set_reply_patience);
        if (!reply)
        {
            return std::unexpected(reply.error());
        }
        return extract_change_id(*reply);
    }

    outcome<pasteboard_change_id> set_pasteboard_image(service_directory &directory,
                                                       std::span<std::uint8_t const> bytes, std::string_view uti)
    {
        if (bytes.empty() || bytes.size() > max_image_bytes)
        {
            return std::unexpected(make_failure("pasteboard", 0, "image is empty or too large for the pasteboard"));
        }
        outcome<std::unique_ptr<remote_xpc_connection>> connection = directory.connect(pasteboard_service_name);
        if (!connection)
        {
            return std::unexpected(connection.error());
        }
        xpc_value const request = build_pasteboard_set_image_request(bytes, uti, general_pasteboard);
        outcome<xpc_value> const reply = (*connection)->request(request, set_reply_patience);
        if (!reply)
        {
            return std::unexpected(reply.error());
        }
        return extract_change_id(*reply);
    }

    struct pasteboard_monitor::state
    {
        struct outgoing_item
        {
            bool is_image = false;
            std::string text;
            std::vector<std::uint8_t> image;
            std::string uti;
        };

        struct recent_entry
        {
            digest_bytes digest{};
            std::chrono::steady_clock::time_point sent_at{};
        };

        service_directory *directory = nullptr;
        change_callback on_change;

        std::atomic<bool> stopping{false};
        std::atomic<bool> silent{false};

        // Guards outgoing queue, echo suppression tables, and active_sets.
        std::mutex mutex;
        std::condition_variable wake_sender;
        std::condition_variable set_finished;
        std::optional<outgoing_item> pending_outgoing; // latest PC copy wins
        std::size_t active_sets = 0;
        std::vector<pasteboard_change_id> own_changes;
        std::vector<recent_entry> recent_host;

        // Used by stop() to unblock a raw notification proxy shim stream.
        std::mutex shim_mutex;
        byte_stream *active_shim = nullptr;

        // Only touched by the watch thread.
        pasteboard_change_id last_change;
        bool initialized = false;

        std::thread watch_thread;
        std::thread sender_thread;

        void record_recent(digest_bytes const &digest)
        {
            auto const now = std::chrono::steady_clock::now();
            std::scoped_lock lock{mutex};
            std::erase_if(recent_host,
                          [now](recent_entry const &entry) { return now - entry.sent_at >= echo_window; });
            for (recent_entry &entry : recent_host)
            {
                if (entry.digest == digest)
                {
                    entry.sent_at = now;
                    return;
                }
            }
            recent_host.push_back({digest, now});
        }

        void record_own_change(pasteboard_change_id const &change, digest_bytes const &digest)
        {
            auto const now = std::chrono::steady_clock::now();
            std::scoped_lock lock{mutex};
            if (change.valid)
            {
                if (std::ranges::find(own_changes, change) == own_changes.end())
                {
                    own_changes.push_back(change);
                    if (own_changes.size() > max_own_changes)
                    {
                        own_changes.erase(own_changes.begin());
                    }
                }
            }
            for (recent_entry &entry : recent_host)
            {
                if (entry.digest == digest)
                {
                    entry.sent_at = now;
                    return;
                }
            }
            recent_host.push_back({digest, now});
        }

        [[nodiscard]] bool is_own_echo(pasteboard_change_id const &change, pasteboard_content const &content)
        {
            digest_bytes const digest =
                !content.image.empty() ? sha256_of(content.image) : sha256_of(*content.text);
            auto const now = std::chrono::steady_clock::now();
            std::scoped_lock lock{mutex};
            std::erase_if(recent_host,
                          [now](recent_entry const &entry) { return now - entry.sent_at >= echo_window; });
            if (change.valid && std::ranges::find(own_changes, change) != own_changes.end())
            {
                return true;
            }
            return std::ranges::any_of(recent_host,
                                       [&digest](recent_entry const &entry) { return entry.digest == digest; });
        }

        void check_device_pasteboard()
        {
            if (stopping.load())
            {
                return;
            }
            outcome<pasteboard_snapshot> const pulled = pull_pasteboard(*directory, policy_promise_secondary);
            if (!pulled)
            {
                if (!stopping.load())
                {
                    log::debug("pasteboard: pull failed ({})", pulled.error().describe());
                }
                return;
            }
            // Wait briefly if a host SET is still awaiting its SET_REPLY so we
            // have its change_id before deciding whether this is an echo.
            {
                std::unique_lock lock{mutex};
                set_finished.wait_for(lock, pending_set_wait,
                                      [this] { return stopping.load() || active_sets == 0; });
            }
            if (stopping.load())
            {
                return;
            }
            if (pulled->change.valid && last_change.valid && pulled->change == last_change)
            {
                return;
            }
            if (pulled->change.valid)
            {
                last_change = pulled->change;
            }
            if (pulled->content.empty())
            {
                return;
            }
            if (is_own_echo(pulled->change, pulled->content))
            {
                return;
            }
            if (!silent.load() && on_change)
            {
                on_change(pulled->content);
            }
        }

        void initialize_baseline()
        {
            if (!initialized)
            {
                outcome<pasteboard_snapshot> const initial = pull_pasteboard(*directory, policy_all_promised);
                if (initial)
                {
                    last_change = initial->change;
                    initialized = true;
                    log::info("pasteboard: shared clipboard ready (watching phone pasteboard)");
                }
                else
                {
                    log::debug("pasteboard: baseline pull failed ({})", initial.error().describe());
                }
            }
            else
            {
                // A copy may have been made while the notification stream was reconnecting.
                check_device_pasteboard();
            }
        }

        void watch_remote_xpc()
        {
            outcome<std::unique_ptr<remote_xpc_connection>> proxy =
                directory->connect(notification_proxy_remote_name);
            if (!proxy)
            {
                log::debug("pasteboard: notification proxy connect failed ({})", proxy.error().describe());
                return;
            }
            xpc_value observe = xpc_value::of_dictionary();
            observe.set("Command", xpc_value::of_text("ObserveNotification"));
            observe.set("Name", xpc_value::of_text(pasteboard_changed_notification));
            if (status const sent = (*proxy)->send(observe); !sent)
            {
                log::debug("pasteboard: ObserveNotification failed ({})", sent.error().describe());
                return;
            }
            initialize_baseline();
            while (!stopping.load() && (*proxy)->alive())
            {
                outcome<xpc_value> const event = (*proxy)->receive(poll_slice);
                if (!event)
                {
                    continue; // normal idle poll slice, or connection closed (checked by alive())
                }
                xpc_value const *const name = event->find("Name");
                if (name != nullptr && name->as_text() == pasteboard_changed_notification)
                {
                    check_device_pasteboard();
                }
            }
        }

        void watch_shim()
        {
            outcome<std::unique_ptr<byte_stream>> stream = directory->connect_raw(notification_proxy_shim_name);
            if (!stream)
            {
                log::debug("pasteboard: notification proxy shim connect failed ({})", stream.error().describe());
                return;
            }
            (*stream)->set_read_patience(no_read_limit);
            {
                std::scoped_lock lock{shim_mutex};
                active_shim = stream->get();
            }
            struct shim_guard
            {
                state *owner;
                ~shim_guard()
                {
                    std::scoped_lock lock{owner->shim_mutex};
                    owner->active_shim = nullptr;
                }
            } const guard{this};

            property_list observe;
            observe.set_text("Command", "ObserveNotification");
            observe.set_text("Name", pasteboard_changed_notification);
            if (status const sent = send_property_list(**stream, observe); !sent)
            {
                log::debug("pasteboard: shim ObserveNotification failed ({})", sent.error().describe());
                return;
            }
            initialize_baseline();
            while (!stopping.load())
            {
                outcome<property_list> const event = receive_property_list(**stream);
                if (!event)
                {
                    return;
                }
                if (event->root().item("Name").text() == pasteboard_changed_notification)
                {
                    check_device_pasteboard();
                }
            }
        }

        void watch_loop()
        {
            bool const use_remote = directory->offers(notification_proxy_remote_name);
            while (!stopping.load())
            {
                if (use_remote)
                {
                    watch_remote_xpc();
                }
                else
                {
                    watch_shim();
                }
                if (stopping.load())
                {
                    return;
                }
                std::unique_lock lock{mutex};
                wake_sender.wait_for(lock, reconnect_delay, [this] { return stopping.load(); });
            }
        }

        void send_one(outgoing_item const &item)
        {
            digest_bytes const digest = item.is_image ? sha256_of(item.image) : sha256_of(item.text);
            record_recent(digest);

            {
                std::scoped_lock lock{mutex};
                ++active_sets;
            }
            struct active_guard
            {
                state *owner;
                ~active_guard()
                {
                    {
                        std::scoped_lock lock{owner->mutex};
                        --owner->active_sets;
                    }
                    owner->set_finished.notify_all();
                }
            } const guard{this};

            outcome<std::unique_ptr<remote_xpc_connection>> connection =
                directory->connect(pasteboard_service_name);
            if (!connection)
            {
                log::debug("pasteboard: SET connect failed ({})", connection.error().describe());
                return;
            }
            xpc_value const request =
                item.is_image ? build_pasteboard_set_image_request(item.image, item.uti, general_pasteboard)
                              : build_pasteboard_set_text_request(item.text, general_pasteboard);
            if (status const sent = (*connection)->begin_request(request); !sent)
            {
                log::debug("pasteboard: SET send failed ({})", sent.error().describe());
                return;
            }
            if (item.is_image)
            {
                log::info("pasteboard: sent {} bytes of image ({}) to the phone", item.image.size(), item.uti);
            }
            else
            {
                log::info("pasteboard: sent {} bytes of text to the phone", item.text.size());
            }
            // Wait for SET_REPLY in short slices so stop() returns promptly.
            auto const deadline = std::chrono::steady_clock::now() + set_reply_patience;
            while (!stopping.load() && (*connection)->alive() && std::chrono::steady_clock::now() < deadline)
            {
                outcome<xpc_value> const reply = (*connection)->receive(poll_slice);
                if (reply)
                {
                    record_own_change(extract_change_id(*reply), digest);
                    return;
                }
            }
        }

        void sender_loop()
        {
            for (;;)
            {
                std::optional<outgoing_item> next;
                {
                    std::unique_lock lock{mutex};
                    wake_sender.wait(lock, [this] { return stopping.load() || pending_outgoing.has_value(); });
                    if (stopping.load())
                    {
                        return;
                    }
                    next = std::move(pending_outgoing);
                    pending_outgoing.reset();
                }
                if (next)
                {
                    send_one(*next);
                }
            }
        }
    };

    pasteboard_monitor::pasteboard_monitor(std::unique_ptr<state> created_state)
        : impl{std::move(created_state)}
    {
    }

    pasteboard_monitor::~pasteboard_monitor()
    {
        impl->silent.store(true);
        impl->stopping.store(true);
        {
            std::scoped_lock lock{impl->shim_mutex};
            if (impl->active_shim != nullptr)
            {
                impl->active_shim->shut_down();
            }
        }
        impl->wake_sender.notify_all();
        impl->set_finished.notify_all();
        if (impl->sender_thread.joinable())
        {
            impl->sender_thread.join();
        }
        if (impl->watch_thread.joinable())
        {
            impl->watch_thread.join();
        }
    }

    outcome<std::unique_ptr<pasteboard_monitor>> pasteboard_monitor::start(service_directory &directory,
                                                                           change_callback on_change)
    {
        if (!directory.offers(pasteboard_service_name))
        {
            return std::unexpected(
                make_failure("pasteboard", 0, "the phone does not offer com.apple.coredevice.pasteboardservice"));
        }
        if (!directory.offers(notification_proxy_remote_name) && !directory.offers(notification_proxy_shim_name))
        {
            return std::unexpected(
                make_failure("pasteboard", 0, "the phone does not offer a notification proxy service"));
        }
        auto created = std::make_unique<state>();
        created->directory = &directory;
        created->on_change = std::move(on_change);
        state *const running = created.get();
        try
        {
            created->watch_thread = std::thread{[running] { running->watch_loop(); }};
            created->sender_thread = std::thread{[running] { running->sender_loop(); }};
        }
        catch (std::system_error const &error)
        {
            running->stopping.store(true);
            running->wake_sender.notify_all();
            if (created->watch_thread.joinable())
            {
                created->watch_thread.join();
            }
            if (created->sender_thread.joinable())
            {
                created->sender_thread.join();
            }
            return std::unexpected(make_failure("pasteboard thread", error.code().value(), error.what()));
        }
        return std::unique_ptr<pasteboard_monitor>{new pasteboard_monitor{std::move(created)}};
    }

    void pasteboard_monitor::set_text(std::string utf8)
    {
        if (utf8.empty() || utf8.size() > max_text_bytes || impl->stopping.load())
        {
            return;
        }
        {
            std::scoped_lock lock{impl->mutex};
            impl->pending_outgoing = state::outgoing_item{false, std::move(utf8), {}, {}};
        }
        impl->wake_sender.notify_one();
    }

    void pasteboard_monitor::set_image(std::vector<std::uint8_t> bytes, std::string uti)
    {
        if (bytes.empty() || bytes.size() > max_image_bytes || impl->stopping.load())
        {
            return;
        }
        {
            std::scoped_lock lock{impl->mutex};
            impl->pending_outgoing = state::outgoing_item{true, {}, std::move(bytes), std::move(uti)};
        }
        impl->wake_sender.notify_one();
    }
}
