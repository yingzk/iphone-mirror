// SPDX-License-Identifier: GPL-3.0-or-later
// Shared clipboard with the iPhone through Apple's CoreDevice pasteboard
// service (com.apple.coredevice.pasteboardservice) and notification proxy
// (com.apple.mobile.notification_proxy.remote / .shim.remote) inside the
// developer tunnel.
//
// The wire formats follow what the pymobiledevice3 project found out about
// them (https://github.com/doronz88/pymobiledevice3, GPL-3.0).
//
// Changes on the phone are noticed through the Darwin notification
// "com.apple.pasteboard.notify.changed" and read with the "promiseSecondary"
// policy (avoiding AUTONOTIFY / allResolved stalls on rich Notes copies).
// Content written by this end is suppressed from echoing back using both the
// pasteboard change identifier returned in SET_REPLY and a short-lived SHA-256
// fingerprint window.
//
// All members of pasteboard_monitor may be called from any thread.
export module uxplay_pasteboard;

import std;
import uxplay_status;
import uxplay_core_device;
import uxplay_remote_xpc;

export namespace uxplay
{
    inline constexpr std::string_view pasteboard_service_name = "com.apple.coredevice.pasteboardservice";
    inline constexpr std::string_view notification_proxy_remote_name = "com.apple.mobile.notification_proxy.remote";
    inline constexpr std::string_view notification_proxy_shim_name = "com.apple.mobile.notification_proxy.shim.remote";
    inline constexpr std::string_view pasteboard_changed_notification = "com.apple.pasteboard.notify.changed";

    // What a pasteboard snapshot carried, reduced to the shareable parts:
    // UTF-8 text and/or one encoded image (PNG, JPEG, HEIC, TIFF, GIF, WebP).
    struct pasteboard_content
    {
        std::optional<std::string> text;
        std::vector<std::uint8_t> image;
        std::string image_uti;

        [[nodiscard]] bool empty() const noexcept
        {
            return !text && image.empty();
        }
    };

    // Identifies one revision of the device pasteboard (metadata.nonce + changeCount).
    struct pasteboard_change_id
    {
        std::string nonce;
        std::uint64_t change_count = 0;
        bool valid = false;

        bool operator==(pasteboard_change_id const &other) const = default;
    };

    struct pasteboard_snapshot
    {
        pasteboard_change_id change;
        pasteboard_content content;
    };

    // Pure helpers (unit-tested without a phone)
    [[nodiscard]] xpc_value build_pasteboard_pull_request(std::string_view policy_name = "promiseSecondary",
                                                          std::string_view pasteboard_name = "general");
    [[nodiscard]] xpc_value build_pasteboard_set_text_request(std::string_view utf8,
                                                              std::string_view pasteboard_name = "general");
    [[nodiscard]] xpc_value build_pasteboard_set_image_request(std::span<std::uint8_t const> bytes,
                                                               std::string_view uti = "public.png",
                                                               std::string_view pasteboard_name = "general");
    [[nodiscard]] pasteboard_snapshot parse_pasteboard_snapshot(xpc_value const &reply);

    // One-shot PULL / SET over an existing service directory inside the tunnel.
    [[nodiscard]] outcome<pasteboard_snapshot> pull_pasteboard(service_directory &directory,
                                                               std::string_view policy_name = "promiseSecondary");
    [[nodiscard]] outcome<pasteboard_change_id> set_pasteboard_text(service_directory &directory,
                                                                    std::string_view utf8);
    [[nodiscard]] outcome<pasteboard_change_id> set_pasteboard_image(service_directory &directory,
                                                                     std::span<std::uint8_t const> bytes,
                                                                     std::string_view uti = "public.png");

    // Bidirectional bridge running on its own threads over an existing
    // service_directory (which must outlive this object).
    class pasteboard_monitor
    {
    public:
        using change_callback = std::function<void(pasteboard_content const &)>;

        // Returns an error when the phone does not offer the pasteboard service
        // or neither notification proxy service.
        [[nodiscard]] static outcome<std::unique_ptr<pasteboard_monitor>> start(service_directory &directory,
                                                                                change_callback on_change);

        ~pasteboard_monitor();
        pasteboard_monitor(pasteboard_monitor const &) = delete;
        pasteboard_monitor &operator=(pasteboard_monitor const &) = delete;

        // Copies host text or an encoded image onto the device pasteboard.
        // Non-blocking: queued to the monitor's sender thread; echoes are suppressed.
        void set_text(std::string utf8);
        void set_image(std::vector<std::uint8_t> bytes, std::string uti = "public.png");

    private:
        struct state;

        explicit pasteboard_monitor(std::unique_ptr<state> created_state);

        std::unique_ptr<state> impl;
    };
}
