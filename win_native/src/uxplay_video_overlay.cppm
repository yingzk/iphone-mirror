// SPDX-License-Identifier: MIT
// Player-style control bar over the video window.
//
// A layered, non-activating popup owned by the video window and drawn with
// Direct2D/DirectWrite.  It never touches the video swap chain: while it is
// hidden the window keeps its lowest-latency presentation path (independent
// flip in fullscreen); while it is visible DWM composes it over the video.
// Like a media player it fades in when the pointer moves over the video and
// fades out after a few idle seconds (it stays while the pointer is on it).
//
// UI-thread only: create it on the video window's thread and call every
// member from there.  Commands are delivered on that thread.
export module uxplay_video_overlay;

import std;
import uxplay_status;

export namespace uxplay
{
    // Height of the window's own bars (the title bar across the top and the
    // phone buttons below the picture), in 96-DPI pixels.  Both bars have the
    // same height, so the picture centred between them in the window's client
    // area sits exactly between them.  They have no background of their own:
    // they fade in when the pointer comes over them and out when it leaves.
    inline constexpr int chrome_bar_height_dip = 32;
    // Sent by the bottom bar's empty part to the video window: a finger went
    // down at the phone's bottom edge (a swipe up from the bottom).
    inline constexpr unsigned overlay_bottom_swipe_message = 0x8040; // WM_APP + 0x40

    // Which bar an overlay draws
    enum class overlay_place
    {
        player,    // the fading bar over the picture (full screen)
        title_bar, // the window's title bar: title, settings, minimise, close; drags the window
        nav_bar    // below the picture: Back, Home, App Switcher; the empty part swipes up
    };

    enum class overlay_command
    {
        toggle_fullscreen,
        prefer_usb_link,
        wifi_only,
        toggle_mute,
        apply_data_guard,
        enable_link_adapter,
        save_screenshot,
        open_menu,
        phone_home,
        phone_back,
        app_switcher,
        minimize_window,
        close_window
    };

    // what the bars show
    struct overlay_model
    {
        std::wstring transport; // "USB" / "Wi-Fi"; empty while waiting
        std::wstring detail;    // e.g. "664 × 1440"
        std::wstring title;     // the title bar text
        bool prefer_usb_link = true;
        bool fullscreen = false;
        bool muted = false;
        bool offer_data_guard = false;
        bool offer_enable_adapter = false;
        // controlling the phone: the player bar shows the phone's commands
        // and the bottom bar's buttons are active (dimmed otherwise)
        bool phone_mode = false;
        // the title bar and the bottom bar are shown (windowed, visible, not framing)
        bool chrome_visible = false;

        bool operator==(overlay_model const &other) const = default;
    };

    class video_overlay
    {
    public:
        // owner_window: HWND of the video window
        static outcome<std::unique_ptr<video_overlay>> create(void *owner_window,
                                                              std::function<void(overlay_command command)> on_command,
                                                              overlay_place place = overlay_place::player);

        ~video_overlay();
        video_overlay(video_overlay const &) = delete;
        video_overlay &operator=(video_overlay const &) = delete;

        void set_model(overlay_model model);

        // the pointer moved over the video (player bar) or over a persistent
        // bar's edge of the window (title bar, bottom bar): show the bar,
        // restart the idle timer
        void activity();

        // the owner moved, resized, changed DPI, was shown or hidden: follow it
        void owner_changed();

        // hide at once (owner hidden or minimized)
        void hide();

        // A line of text at the top of the picture that goes away by itself
        // after a moment ("Screenshot saved").  It is a window of its own
        // that lets the mouse through, and shows whether the bar does or not.
        void notice(std::wstring text);

    private:
        struct state;

        explicit video_overlay(std::unique_ptr<state> created_state);

        std::unique_ptr<state> impl;
    };
}
