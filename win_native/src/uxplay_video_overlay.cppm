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
    // Height of the hover title bar above the picture and frosted-glass rim
    // spacing around the left, right and bottom edges, in 96-DPI pixels
    // (macOS iPhone Mirroring style).  The frosted shell sits directly behind
    // the rounded iPhone window so all four curved corners and the outer rim
    // show white frosted glass, with a 1px gray border hugging the phone edge
    // only while the outer shell is visible.
    inline constexpr int chrome_bar_height_dip = 34;
    inline constexpr int chrome_frame_pad_dip = 10;

    // Which bar an overlay draws
    enum class overlay_place
    {
        player,  // the fading bar over the picture (full screen)
        top_bar  // above the picture: macOS iPhone Mirroring style title bar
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
        app_switcher,
        minimize_window,
        close_window
    };

    // what the bars show
    struct overlay_model
    {
        std::wstring transport; // "USB" / "Wi-Fi"; empty while waiting
        std::wstring detail;    // e.g. "664 × 1440"
        bool prefer_usb_link = true;
        bool fullscreen = false;
        bool muted = false;
        bool offer_data_guard = false;
        bool offer_enable_adapter = false;
        // controlling the phone: the player bar shows the phone's commands
        // and the bottom bar's buttons are active (dimmed otherwise)
        bool phone_mode = false;
        // the top bar may show (windowed, visible, not framing)
        bool chrome_visible = false;
        // phone display corner radius as a share of the window's shorter side
        // (0 for square corners, fullscreen or maximized)
        double corner_ratio = 0.0;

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

        // the pointer moved over the video (player bar) or over the top
        // edge / outer border of the window (top bar): show the bar
        void activity();

        // the pointer left the top bar for the picture (or the window): the
        // top bar is gone at once - it is there only while the pointer is
        // on it or at the window's top edge
        void pointer_left();

        // the pointer went down on the picture (a finger, a swipe up from the
        // bottom, a drag): put the bottom bar away at once, whatever holds the
        // mouse (a swipe or a drag holds it, so pointer_left cannot)
        void dismiss();

        // the owner moved, resized, changed DPI, was shown or hidden: follow it
        void owner_changed();

        // the owner is in a modal move/resize loop: keep the hover shell open
        // and tracking it instead of hiding on mouse-leave or idle checks
        void set_dragging(bool active);

        // true while the overlay window is currently shown (including while fading)
        [[nodiscard]] bool is_visible() const;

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

    // What the standby (waiting-for-connection) phone screen shows before an
    // iPhone mirrors or after it disconnects (macOS iPhone Mirroring style).
    struct standby_model
    {
        std::wstring title;
        std::wstring subtitle;
        std::wstring action_label;
        double corner_ratio = 0.0;
        bool button_hovered = false;
        bool button_pressed = false;

        bool operator==(standby_model const &other) const = default;
    };

    // Click-through layered surface owned by the video window that renders the
    // rounded translucent waiting screen while no video stream is active.
    // Never touches DirectComposition, so video_presenter keeps sole ownership
    // of the window's composition target when a stream starts.
    class standby_overlay
    {
    public:
        static outcome<std::unique_ptr<standby_overlay>> create(void *owner_window);

        ~standby_overlay();
        standby_overlay(standby_overlay const &) = delete;
        standby_overlay &operator=(standby_overlay const &) = delete;

        void set_model(standby_model model);
        void show();
        void hide();
        void owner_changed();

        // Hit-test the centered action pill button in owner client pixels.
        [[nodiscard]] bool hit_button(int client_x, int client_y) const;

    private:
        struct state;

        explicit standby_overlay(std::unique_ptr<state> created_state);

        std::unique_ptr<state> impl;
    };
}
