// SPDX-License-Identifier: MIT
module;

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <dbt.h>
#include <dwmapi.h>
#include <shellapi.h>
#include <windowsx.h>
#include <imm.h>
#include <ole2.h>
#include <oleidl.h>

#include "uxplay_version.h"

module uxplay_video_window;

import std;
import uxplay_status;
import uxplay_log;
import uxplay_media_types;
import uxplay_settings;
import uxplay_ui_text;
import uxplay_video_overlay;
import uxplay_remote_control;

namespace uxplay
{
    namespace
    {
        constexpr wchar_t const *window_class_name = video_window_class_name;
        constexpr UINT message_show = WM_APP + 1;
        constexpr UINT message_hide = WM_APP + 2;
        constexpr UINT message_title = WM_APP + 3;
        constexpr UINT message_toggle_fullscreen = WM_APP + 4;
        constexpr UINT message_quit = WM_APP + 5;
        constexpr UINT message_tray_update = WM_APP + 6;
        constexpr UINT message_tray_notify = WM_APP + 7;
        constexpr UINT message_tray_callback = WM_APP + 10;
        constexpr UINT message_overlay_update = WM_APP + 11;
        constexpr UINT tray_icon_id = 1;
        constexpr UINT_PTR cursor_timer_id = 1;
        // While the button holds a finger down on the phone the finger is
        // reported again at this pace even when the pointer rests, so the
        // phone sees a finger that stopped.
        constexpr UINT_PTR pointer_hold_timer_id = 2;
        constexpr UINT pointer_hold_interval_ms = 16;
        // A press this close to the picture's bottom edge (share of its
        // height, never thinner than a few DIP: a real finger has the whole
        // home indicator to aim at) is a swipe up from the bottom, done the
        // way the pull-down from the top is: a live finger goes down at once,
        // on the picture's last row of pixels (the phone's bottom edge, as a
        // press on the first row is its top edge), and follows the pointer
        // 1:1 from there, with the hold timer saying where it rests.  Nothing
        // jumps and nothing is drawn here: the finger is sent as the phone's
        // own bottom-edge gesture (on_edge_pointer: an IndigoDigitizerEvent
        // that names the edge), so iOS runs its own transition under it (up
        // and let go: Home; up and held: the App Switcher; along the edge:
        // the previous app).  A press that hardly moves is a tap where it was
        // pressed.  The bottom bar below the picture drags the window.
        constexpr double bottom_swipe_band = 0.08;
        constexpr int bottom_swipe_band_least_dip = 28;
        constexpr int bottom_swipe_still_dip = 5; // smaller movements are a pointer held still
        // A press this close to the picture's left edge is the phone's back
        // gesture: a live finger goes down at once just inside the left edge
        // as the phone's own left-edge gesture (on_left_edge_pointer: an
        // IndigoDigitizerEvent that names the left edge), and follows the
        // pointer 1:1 to the right, so iOS runs its own back transition under
        // it.  A press that hardly moves is a tap where it was pressed.
        constexpr double left_swipe_band = 0.08;
        constexpr int left_swipe_band_least_dip = 24;
        // same idle time as the control bar (media-player behaviour)
        constexpr UINT cursor_hide_delay_ms = 3000;
        constexpr UINT message_keep_awake = WM_APP + 12;
        constexpr UINT message_detach = WM_APP + 13;
        constexpr UINT message_remote_control = WM_APP + 14;
        constexpr UINT message_notice = WM_APP + 15;
        constexpr UINT message_device_model = WM_APP + 16;
        constexpr UINT message_show_waiting = WM_APP + 17;
        constexpr UINT message_video_stopped = WM_APP + 18;
        // Portrait iPhone aspect ratio used for the waiting-for-connection window
        // before any video stream has reported its own dimensions.
        constexpr int standby_video_width = 440;
        constexpr int standby_video_height = 956;
        // answer to the second-launch message of an instance with our name
        constexpr LRESULT second_launch_answer = 1;

        // Default window size by orientation, as a fraction of the monitor
        // work area: a portrait phone uses most of the height, a landscape
        // one about half the width (a player window, not a maximized one).
        // A size chosen by hand is remembered per orientation.
        constexpr double portrait_height_fraction = 0.9;
        constexpr double landscape_width_fraction = 0.5;
        // limits for a remembered size, and for either edge of any placement
        constexpr double smallest_fraction = 0.15;
        constexpr double largest_fraction = 0.95;
        // a landscape window is not made narrower than this on a small or
        // scaled monitor, and no client edge shorter than this (96-DPI pixels)
        constexpr double landscape_minimum_width = 960.0;
        constexpr int minimum_client_edge = 160;

        // Crop frame drawn by hand: two rings of thin edge windows owned by
        // the video window, a light one inside a dark one, so that the frame
        // shows on any picture.
        constexpr wchar_t const *frame_light_class_name = L"uxplay_native_frame_light";
        constexpr wchar_t const *frame_dark_class_name = L"uxplay_native_frame_dark";
        constexpr wchar_t const *dim_class_name = L"uxplay_native_dim";
        constexpr int frame_light_thickness = 2; // 96-DPI pixels
        constexpr int frame_dark_thickness = 1;
        // a frame smaller than this (96-DPI pixels), or than this share of the
        // picture, is a click and not a selection
        constexpr int smallest_selection_edge = 24;
        constexpr double smallest_selection_fraction = 0.05;

        // per-user settings (uxplay_settings)
        constexpr std::wstring_view setting_landscape_size = L"window_landscape_permille";
        constexpr std::wstring_view setting_portrait_size = L"window_portrait_permille";
        constexpr std::wstring_view setting_center_x = L"window_center_x";
        constexpr std::wstring_view setting_center_y = L"window_center_y";
        constexpr std::wstring_view setting_always_on_top = L"always_on_top";

        enum menu_identifier : UINT
        {
            menu_fullscreen = 100,
            menu_always_on_top,
            menu_data_guard,
            menu_enable_adapter,
            menu_prefer_usb,
            menu_wifi_only,
            menu_mute,
            menu_mode_quality,
            menu_mode_balanced,
            menu_mode_performance,
            menu_mode_latency,
            menu_crop_off,
            menu_crop_automatic,
            menu_crop_select,
            menu_remote_control,
            menu_clipboard_sync,
            menu_screenshot,
            menu_autostart,
            menu_open_log,
            menu_check_for_updates,
            menu_about,
            menu_exit
        };

        RECT monitor_rect(HMONITOR monitor, bool work_area)
        {
            MONITORINFO info{};
            info.cbSize = sizeof(info);
            GetMonitorInfoW(monitor, &info);
            return work_area ? info.rcWork : info.rcMonitor;
        }

        RECT monitor_rect(HWND window, bool work_area)
        {
            return monitor_rect(MonitorFromWindow(window, MONITOR_DEFAULTTOPRIMARY), work_area);
        }

        // The height of the title bar (top) and of the phone's button bar
        // (bottom) in pixels for the window's DPI; both are the same height
        // (chrome_bar_height_dip), so the centred picture fits between them.
        int chrome_bar_pixels(HWND window)
        {
            return MulDiv(chrome_bar_height_dip, static_cast<int>(GetDpiForWindow(window)), 96);
        }

        using settings::store_number;
        using settings::stored_number;

        // The corners of the window are the screen's: the AirPlay client's
        // model (ProductType, "iPhone18,1") says whether the screen has
        // rounded corners and how round they are.  An iPhone 16 Pro Max
        // screen is 440 pt wide with a corner radius of 62 pt; an iPad with a
        // rounded display is about 18 pt on 834 pt.  Both are community
        // measurements, not ones Apple publishes; the radius is that share of
        // the window's shorter side whatever size (and way up) the window has.
        constexpr double phone_corner_ratio = 62.0 / 440.0;
        constexpr double tablet_corner_ratio = 18.0 / 834.0;

        std::optional<std::pair<int, int>> model_number(std::wstring_view model, std::wstring_view prefix)
        {
            if (!model.starts_with(prefix))
            {
                return std::nullopt;
            }
            std::wstring_view const rest = model.substr(prefix.size());
            auto const comma = rest.find(L',');
            std::wstring_view const major = rest.substr(0, comma);
            bool const has_minor = comma != std::wstring_view::npos;
            std::wstring_view const minor = has_minor ? rest.substr(comma + 1) : std::wstring_view{};
            auto number = [](std::wstring_view text) -> std::optional<int>
            {
                if (text.empty() || text.find_first_not_of(L"0123456789") != std::wstring_view::npos)
                {
                    return std::nullopt;
                }
                int value = 0;
                for (wchar_t const digit : text)
                {
                    value = value * 10 + (digit - L'0');
                }
                return value;
            };
            std::optional<int> const first = number(major);
            std::optional<int> const second = has_minor ? number(minor) : std::optional<int>{0};
            if (!first || !second)
            {
                return std::nullopt;
            }
            return std::pair{*first, *second};
        }

        // 0: the screen has square corners (or the sender is not an iPhone or
        // an iPad with a rounded display)
        double device_corner_ratio(std::wstring_view model)
        {
            if (auto const iphone = model_number(model, L"iPhone"))
            {
                auto const [major, minor] = *iphone;
                // rounded displays: iPhone X (iPhone10,3 / iPhone10,6) and
                // every iPhone 11 and later, except the SE models (iPhone12,8
                // and iPhone14,6) and the iPhone 8 / 8 Plus (square LCD)
                bool const square = major < 10 || (major == 10 && minor != 3 && minor != 6) ||
                                    (major == 12 && minor == 8) || (major == 14 && minor == 6);
                return square ? 0.0 : phone_corner_ratio;
            }
            if (auto const ipad = model_number(model, L"iPad"))
            {
                int const major = ipad->first;
                // rounded displays: the iPad Pro from 2018 (iPad8,x) and the
                // iPad Air 4, iPad 10 and later (iPad13,x onwards); the older
                // iPads (iPad11,x and earlier) have square LCD corners
                return (major == 8 || major >= 13) ? tablet_corner_ratio : 0.0;
            }
            // no model (an old sender): the phone's corners, as before; any
            // other device (Mac, Apple TV) has square corners
            return model.empty() ? phone_corner_ratio : 0.0;
        }

        // Shapes a window (its client area is the whole window) with the
        // screen's corners, cut along the pixel grid; an empty size or a
        // square screen takes the shape away again.  Only for the darkening
        // layer: the picture's window gets its anti-aliased corners from the
        // presenter.
        void shape_like_phone(HWND target, LONG width, LONG height, double ratio)
        {
            if (width <= 0 || height <= 0 || ratio <= 0.0)
            {
                SetWindowRgn(target, nullptr, TRUE);
                return;
            }
            LONG const radius = static_cast<LONG>(std::lround(std::min(width, height) * ratio));
            // the right and bottom edges of a rounded region are exclusive, so one more
            HRGN const region = CreateRoundRectRgn(0, 0, width + 1, height + 1, radius * 2, radius * 2);
            if (region != nullptr && SetWindowRgn(target, region, TRUE) == 0)
            {
                DeleteObject(region); // the window owns it only when this succeeded
            }
        }

        // Dark caption and border, like a media player (Windows 10 20H1+ /
        // Windows 11); older systems keep the default frame.  The window is
        // shaped like the phone: no title bar, rounded corners and a shadow
        // (DWM; ignored on systems that do not know the attributes).
        void use_dark_frame(HWND window)
        {
            BOOL const dark = TRUE;
            constexpr DWORD immersive_dark_mode = 20;         // DWMWA_USE_IMMERSIVE_DARK_MODE
            constexpr DWORD immersive_dark_mode_pre_20h1 = 19; // same attribute before Windows 10 20H1
            if (FAILED(DwmSetWindowAttribute(window, immersive_dark_mode, &dark, sizeof(dark))))
            {
                DwmSetWindowAttribute(window, immersive_dark_mode_pre_20h1, &dark, sizeof(dark));
            }
            COLORREF const black = RGB(0, 0, 0);
            constexpr DWORD border_color = 34;  // DWMWA_BORDER_COLOR (Windows 11)
            constexpr DWORD caption_color = 35; // DWMWA_CAPTION_COLOR (Windows 11)
            DwmSetWindowAttribute(window, caption_color, &black, sizeof(black));
            DWORD const no_border = 0xFFFFFFFE; // DWMWA_COLOR_NONE: DWM draws no border line
            DwmSetWindowAttribute(window, border_color, &no_border, sizeof(no_border));
            // the corners are the phone's (shape_like_phone), not the system's fixed ones
            DWORD const square_corners = 1; // DWMWCP_DONOTROUND
            constexpr DWORD window_corner_preference = 33; // DWMWA_WINDOW_CORNER_PREFERENCE
            DwmSetWindowAttribute(window, window_corner_preference, &square_corners, sizeof(square_corners));
            // no DwmExtendFrameIntoClientArea (the trick that gives a popup a shadow):
            // it makes DWM paint the transparent corners of the window black, and its
            // shadow would not follow the rounded corners anyway
        }

        // A file drag over the picture (IDropTarget): only file lists are
        // taken; what the files are is decided where they are handled.
        class drop_target final : public IDropTarget
        {
        public:
            using drop_callback = std::function<void(std::vector<std::wstring> const &)>;
            using over_callback = std::function<void(bool)>;

            drop_target(drop_callback on_drop, over_callback on_over)
                : on_drop_{std::move(on_drop)},
                  on_over_{std::move(on_over)}
            {
            }

            HRESULT STDMETHODCALLTYPE QueryInterface(REFIID id, void **out) override
            {
                if (out == nullptr)
                {
                    return E_POINTER;
                }
                if (id == IID_IUnknown || id == IID_IDropTarget)
                {
                    *out = static_cast<IDropTarget *>(this);
                    AddRef();
                    return S_OK;
                }
                *out = nullptr;
                return E_NOINTERFACE;
            }

            ULONG STDMETHODCALLTYPE AddRef() override
            {
                return ++references_;
            }

            ULONG STDMETHODCALLTYPE Release() override
            {
                ULONG const left = --references_;
                if (left == 0)
                {
                    delete this;
                }
                return left;
            }

            HRESULT STDMETHODCALLTYPE DragEnter(IDataObject *data, DWORD, POINTL, DWORD *effect) override
            {
                accepts_files_ = has_files(data);
                if (accepts_files_ && on_over_)
                {
                    on_over_(true);
                }
                *effect = accepts_files_ ? DROPEFFECT_COPY : DROPEFFECT_NONE;
                return S_OK;
            }

            HRESULT STDMETHODCALLTYPE DragOver(DWORD, POINTL, DWORD *effect) override
            {
                *effect = accepts_files_ ? DROPEFFECT_COPY : DROPEFFECT_NONE;
                return S_OK;
            }

            HRESULT STDMETHODCALLTYPE DragLeave() override
            {
                accepts_files_ = false;
                if (on_over_)
                {
                    on_over_(false);
                }
                return S_OK;
            }

            HRESULT STDMETHODCALLTYPE Drop(IDataObject *data, DWORD, POINTL, DWORD *effect) override
            {
                std::vector<std::wstring> paths;
                bool const read = accepts_files_ && read_paths(data, paths);
                accepts_files_ = false;
                *effect = read ? DROPEFFECT_COPY : DROPEFFECT_NONE;
                if (on_over_)
                {
                    on_over_(false);
                }
                if (read && on_drop_)
                {
                    on_drop_(paths);
                }
                return S_OK;
            }

        private:
            static bool has_files(IDataObject *data)
            {
                if (data == nullptr)
                {
                    return false;
                }
                FORMATETC format{CF_HDROP, nullptr, DVASPECT_CONTENT, -1, TYMED_HGLOBAL};
                return data->QueryGetData(&format) == S_OK;
            }

            static bool read_paths(IDataObject *data, std::vector<std::wstring> &paths)
            {
                if (data == nullptr)
                {
                    return false;
                }
                FORMATETC format{CF_HDROP, nullptr, DVASPECT_CONTENT, -1, TYMED_HGLOBAL};
                STGMEDIUM medium{};
                if (FAILED(data->GetData(&format, &medium)))
                {
                    return false;
                }
                HDROP const drop = static_cast<HDROP>(GlobalLock(medium.hGlobal));
                if (drop != nullptr)
                {
                    UINT const count = DragQueryFileW(drop, 0xFFFFFFFFU, nullptr, 0);
                    for (UINT index = 0; index < count; ++index)
                    {
                        UINT const length = DragQueryFileW(drop, index, nullptr, 0);
                        if (length == 0)
                        {
                            continue;
                        }
                        std::wstring path(length + 1, L'\0');
                        DragQueryFileW(drop, index, path.data(), length + 1);
                        path.resize(length);
                        paths.push_back(std::move(path));
                    }
                    GlobalUnlock(medium.hGlobal);
                }
                ReleaseStgMedium(&medium);
                return !paths.empty();
            }

            std::atomic<ULONG> references_{1};
            bool accepts_files_ = false; // UI thread only (OLE calls arrive on it)
            drop_callback on_drop_;
            over_callback on_over_;
        };

        template <std::size_t size>
        void copy_text(wchar_t (&destination)[size], std::wstring_view text)
        {
            std::size_t const count = std::min(text.size(), size - 1);
            std::copy_n(text.data(), count, destination);
            destination[count] = L'\0';
        }

        // Brings a window to the front even when another process owns the
        // foreground (mirroring starts from the phone, not from a click here).
        void bring_to_front(HWND window)
        {
            SetWindowPos(window, HWND_TOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_SHOWWINDOW);
            SetWindowPos(window, HWND_NOTOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_SHOWWINDOW);
            HWND const foreground = GetForegroundWindow();
            DWORD const foreground_thread = foreground != nullptr ? GetWindowThreadProcessId(foreground, nullptr) : 0;
            DWORD const own_thread = GetCurrentThreadId();
            bool const attached = foreground_thread != 0 && foreground_thread != own_thread &&
                                  AttachThreadInput(foreground_thread, own_thread, TRUE) != 0;
            SetForegroundWindow(window);
            SetActiveWindow(window);
            if (attached)
            {
                AttachThreadInput(foreground_thread, own_thread, FALSE);
            }
        }
    }

    struct video_window::state
    {
        window_callbacks callbacks;
        std::wstring receiver_name;
        std::wstring pending_title;
        std::wstring status_text = L"" UXPLAY_PRODUCT_NAME;
        std::wstring notify_title;
        std::wstring notify_text;
        std::optional<tray_command> notify_action;
        std::optional<tray_command> balloon_action; // UI thread only
        std::wstring notice_text;                   // the line to show on the picture (notice)
        std::wstring usb_link_text{ui_string(ui_text::usb_checking)};
        mutable std::mutex text_mutex;
        HWND window = nullptr;
        HDEVNOTIFY device_notification = nullptr;
        std::thread ui_thread;
        std::atomic<bool> is_visible{false};
        std::atomic<bool> is_fullscreen{false};
        std::atomic<bool> data_guard_offer{false};
        std::atomic<bool> enable_adapter_offer{false};
        std::atomic<bool> prefer_usb_link{true};
        std::atomic<bool> muted{false};
        std::atomic<bool> always_on_top{false};
        std::atomic<bool> autostart{false};
        std::atomic<bool> log_available{false};
        std::atomic<bool> stream_active{false};
        std::atomic<performance_mode> mode{performance_mode::balanced};
        std::atomic<crop_mode> crop{crop_mode::off};
        // remote control: chosen in the menu / input goes to the phone
        std::atomic<bool> control_wanted{false};
        std::atomic<bool> control_ready{false};
        std::atomic<bool> clipboard_sync{true};
        bool clipboard_listener_added = false; // UI thread only
        std::wstring stream_transport; // guarded by text_mutex
        std::wstring stream_detail;    // guarded by text_mutex
        std::wstring device_model;     // guarded by text_mutex: AirPlay client model ("iPhone18,1")
        std::unique_ptr<video_overlay> overlay;   // UI thread only: the fading bar in full screen
        std::unique_ptr<video_overlay> top_bar;   // UI thread only: hover title bar above the picture
        std::unique_ptr<standby_overlay> standby; // UI thread only: waiting-for-connection screen
        IDropTarget *drop = nullptr;              // UI thread only (OLE keeps it until RevokeDragDrop)
        bool ole_initialized = false;
        // a translucent dark window over the picture while the phone is
        // controlled and another window has the keys (UI thread only)
        HWND dim_window = nullptr;
        HWND quick_input_window = nullptr;
        HWND quick_input_edit = nullptr;
        HFONT quick_input_font = nullptr;
        WNDPROC quick_input_edit_orig_proc = nullptr;
        bool window_active = true;
        POINT last_pointer{LONG_MIN, LONG_MIN};
        bool fullscreen_wanted = false; // "-fs", then whatever the user last chose
        bool shown_once = false;
        bool has_video = false;              // UI thread only: true while showing AirPlay video
        bool standby_button_hovered = false; // UI thread only: waiting-screen action pill
        bool standby_button_pressed = false;
        bool internal_show = false;          // guards WM_SHOWWINDOW from external callers
        bool cursor_hidden = false;
        bool tray_wanted = false;
        bool tray_added = false;
        UINT taskbar_created_message = 0;
        UINT second_launch_message = 0;
        std::uintptr_t instance_tag = 0; // second_launch_tag of this receiver's name
        int video_width = 0;
        int video_height = 0;
        WINDOWPLACEMENT saved_placement{};
        LONG_PTR saved_style = 0;
        // UI thread only: window size and position memory
        std::optional<double> landscape_fraction; // size chosen by hand, of the work-area width
        std::optional<double> portrait_fraction;  // of the work-area height
        std::optional<POINT> remembered_center;   // from the previous run, used for the first show
        bool placement_pending = false;           // the aspect changed while fullscreen or maximized
        bool placing = false;                     // place_for_video is moving the window
        bool resized_by_user = false;             // a WM_SIZING drag is in progress
        bool size_move_loop = false;              // the user is moving or sizing the window (modal loop)
        bool owner_mouse_tracked = false;         // TME_LEAVE is armed on the window itself
        bool owner_nc_mouse_tracked = false;      // TME_LEAVE | TME_NONCLIENT is armed on the border
        // UI thread only: framing a crop by hand
        bool framing = false;      // armed: the next drag frames the part to show
        bool framing_drag = false; // the button is down
        POINT frame_anchor{};      // client coordinates
        POINT frame_corner{};
        std::array<HWND, 8> frame_edges{}; // light ring, dark ring; created on first use
        bool frame_failure_logged = false;
        bool detached = false; // UI thread only: the owner wants no callback any more
        // the right button just cancelled a frame: its release opens no menu
        bool right_click_consumed = false;
        // UI thread only: remote control
        bool pointer_pressed = false;           // the left button is a finger on the phone
        std::pair<double, double> pointer_position{}; // where it was last, as fractions of the picture
        // a swipe up from the bottom (see bottom_swipe_band): pressed on the
        // bottom band (swiping, with pointer_pressed: the finger on the
        // phone's bottom edge); where it was pressed (client coordinates);
        // whether the pointer has moved more than a few pixels since
        bool swiping = false;
        bool swipe_moved = false;
        POINT swipe_from{};
        // a press on the left band (see left_swipe_band): a finger on the
        // phone's left edge as an ordinary touch (the back gesture).  The
        // finger does not go down until the pointer really drags, so a press
        // that never moves stays a tap where it was pressed.
        bool left_swiping = false;
        bool left_swipe_moved = false;
        POINT left_swipe_from{};
        // when the last move went to the phone: the hold timer does not repeat
        // the position right after a move already gave it
        std::chrono::steady_clock::time_point pointer_moved_at{};
        std::vector<std::uint8_t> held_keys;    // HID usages down on the phone
        // the Esc press that is down now was the window's (it left full screen
        // or cancelled a frame): its auto-repeat and its release are not keys
        // for the phone
        bool escape_taken = false;

        [[nodiscard]] bool controlling() const;
        [[nodiscard]] std::optional<std::pair<double, double>> picture_fraction(POINT client, bool clamp) const;
        [[nodiscard]] std::optional<std::pair<double, double>> pointer_fraction(POINT client) const;
        void apply_remote_control();
        void release_remote_input();
        void begin_bottom_swipe(POINT client);
        void move_bottom_swipe(POINT client);
        void end_bottom_swipe(std::optional<POINT> released);
        [[nodiscard]] double bottom_swipe_travel(POINT client) const;
        void begin_left_swipe(POINT client);
        void move_left_swipe(POINT client);
        void end_left_swipe(std::optional<POINT> released);
        [[nodiscard]] double left_swipe_travel(POINT client) const;
        [[nodiscard]] bool control_key(bool pressed, WPARAM key, LPARAM details);
        bool input_method_detached{false};
        void update_dim();
        void destroy_dim();
        void open_quick_input();
        void close_quick_input(bool submit);
        void destroy_quick_input();
        static LRESULT CALLBACK quick_input_edit_proc(HWND edit, UINT message, WPARAM wparam, LPARAM lparam);
        static LRESULT CALLBACK quick_input_wnd_proc(HWND hwnd, UINT message, WPARAM wparam, LPARAM lparam);

        [[nodiscard]] RECT picture_rectangle() const;
        void report_client_size();
        double corner_ratio(); // of the connected device's screen, from its model
        void owner_changed_overlays();
        void begin_framing();
        void end_framing();
        void update_frame();
        void hide_frame();
        void finish_framing();
        void enter_fullscreen();
        void leave_fullscreen();
        void set_fullscreen(bool enable);
        void place_for_video(bool keep_center);
        void step_window_size(int direction); // -1 smaller, 0 default, +1 larger (Ctrl - / 0 / +)
        [[nodiscard]] bool cursor_on_top_bar() const;
        [[nodiscard]] bool point_on_hover_border(POINT client_pt) const;
        void constrain_to_video_aspect(WPARAM edge, RECT &outer) const;
        void remember_placement(bool size_changed);
        void load_window_memory();
        void apply_always_on_top();
        void apply_keep_awake();
        void show_cursor_again();
        void add_tray_icon();
        void update_tray_icon();
        void remove_tray_icon();
        void show_tray_menu();
        void tray(tray_command command);
        void refresh_standby();
        void show_waiting_window();
        void refresh_overlay();
        void on_overlay_command(overlay_command command);
        LRESULT handle(UINT message, WPARAM wparam, LPARAM lparam);

        static LRESULT CALLBACK procedure(HWND window, UINT message, WPARAM wparam, LPARAM lparam);
    };

    LRESULT CALLBACK video_window::state::procedure(HWND window, UINT message, WPARAM wparam, LPARAM lparam)
    {
        if (message == WM_NCCREATE)
        {
            auto const *creation = reinterpret_cast<CREATESTRUCTW const *>(lparam);
            SetWindowLongPtrW(window, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(creation->lpCreateParams));
        }
        auto *owner = reinterpret_cast<state *>(GetWindowLongPtrW(window, GWLP_USERDATA));
        if (owner == nullptr || owner->window == nullptr)
        {
            return DefWindowProcW(window, message, wparam, lparam);
        }
        return owner->handle(message, wparam, lparam);
    }

    void video_window::state::enter_fullscreen()
    {
        if (is_fullscreen.load())
        {
            return;
        }
        saved_placement.length = sizeof(WINDOWPLACEMENT);
        GetWindowPlacement(window, &saved_placement);
        saved_style = GetWindowLongPtrW(window, GWL_STYLE);
        RECT const monitor = monitor_rect(window, false);
        SetWindowLongPtrW(window, GWL_STYLE, (saved_style & ~WS_OVERLAPPEDWINDOW) | WS_POPUP);
        SetWindowPos(window, HWND_TOP, monitor.left, monitor.top, monitor.right - monitor.left,
                     monitor.bottom - monitor.top, SWP_NOOWNERZORDER | SWP_FRAMECHANGED | SWP_SHOWWINDOW);
        is_fullscreen.store(true);
        report_client_size(); // full screen keeps no rows for the bar
        SetTimer(window, cursor_timer_id, cursor_hide_delay_ms, nullptr);
        refresh_overlay();
        owner_changed_overlays();
        if (!detached && callbacks.on_fullscreen_changed)
        {
            callbacks.on_fullscreen_changed(true);
        }
    }

    void video_window::state::leave_fullscreen()
    {
        if (!is_fullscreen.load())
        {
            return;
        }
        KillTimer(window, cursor_timer_id);
        show_cursor_again();
        SetWindowLongPtrW(window, GWL_STYLE, saved_style);
        SetWindowPlacement(window, &saved_placement);
        SetWindowPos(window, nullptr, 0, 0, 0, 0,
                     SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_NOOWNERZORDER | SWP_FRAMECHANGED);
        is_fullscreen.store(false);
        report_client_size(); // the windowed picture keeps the bar's rows below it
        apply_always_on_top();
        if (placement_pending && !IsZoomed(window))
        {
            // the phone rotated while fullscreen: the restored window still
            // has the old orientation's shape
            place_for_video(true);
        }
        refresh_overlay();
        owner_changed_overlays();
        if (!detached && callbacks.on_fullscreen_changed)
        {
            callbacks.on_fullscreen_changed(false);
        }
    }

    void video_window::state::set_fullscreen(bool enable)
    {
        end_framing(); // a frame being drawn belongs to the old window shape
        fullscreen_wanted = enable;
        if (enable)
        {
            enter_fullscreen();
        }
        else
        {
            leave_fullscreen();
        }
    }

    void video_window::state::show_cursor_again()
    {
        if (cursor_hidden)
        {
            cursor_hidden = false;
            SetCursor(LoadCursorW(nullptr, IDC_ARROW));
        }
    }

    // The screen's corner share of the connected device (0: square corners)
    double video_window::state::corner_ratio()
    {
        std::wstring model;
        {
            std::scoped_lock lock{text_mutex};
            model = device_model;
        }
        return device_corner_ratio(model);
    }

    // The presenter learns the client area.  The window is the picture alone:
    // the bottom bar is a strip that hangs just below the window (an overlay
    // window of its own), so there are no rows kept free inside the client and
    // nothing black is left behind when the bar is not shown.
    void video_window::state::report_client_size()
    {
        if (detached || !callbacks.on_client_resized || IsIconic(window) != FALSE)
        {
            return;
        }
        RECT client{};
        GetClientRect(window, &client);
        // the screen's rounded corners, in a window (not full screen, not
        // maximized); the presenter makes them transparent, anti-aliased
        bool const rounded = !is_fullscreen.load() && IsZoomed(window) == FALSE;
        int const radius =
            rounded ? static_cast<int>(std::lround(std::min(client.right, client.bottom) * corner_ratio())) : 0;
        callbacks.on_client_resized(client.right, client.bottom, 0, radius);
    }

    // The part of the client area the picture occupies: the presenter shows
    // it with its aspect ratio in the client area, centred (bars only when the
    // window has another shape: fullscreen, maximized).
    RECT video_window::state::picture_rectangle() const
    {
        RECT client{};
        GetClientRect(window, &client);
        LONG const fit_height = std::max<LONG>(client.bottom, 1);
        if (video_width <= 0 || video_height <= 0 || client.right <= 0 || client.bottom <= 0)
        {
            client.bottom = fit_height;
            return client;
        }
        double const scale = std::min(static_cast<double>(client.right) / video_width,
                                      static_cast<double>(fit_height) / video_height);
        auto const width = static_cast<LONG>(std::lround(video_width * scale));
        auto const height = static_cast<LONG>(std::lround(video_height * scale));
        RECT picture{};
        picture.left = (client.right - width) / 2;
        picture.top = (fit_height - height) / 2;
        picture.right = picture.left + width;
        picture.bottom = picture.top + height;
        return picture;
    }

    // Input on the picture goes to the phone.
    bool video_window::state::controlling() const
    {
        return has_video && control_ready.load() && !framing && is_visible.load();
    }

    // The window moved, resized, changed DPI or full screen: the bars follow.
    void video_window::state::owner_changed_overlays()
    {
        if (overlay)
        {
            overlay->owner_changed();
        }
        if (top_bar)
        {
            top_bar->owner_changed();
        }
        if (standby)
        {
            standby->owner_changed();
        }
    }

    // A client position as fractions of the picture.  Outside the picture (the
    // bars of a window with another shape) it is nothing, or the nearest
    // position on it when `clamp` is set (a drag that left the picture).
    std::optional<std::pair<double, double>> video_window::state::picture_fraction(POINT client, bool clamp) const
    {
        RECT const picture = picture_rectangle();
        LONG const width = picture.right - picture.left;
        LONG const height = picture.bottom - picture.top;
        if (width <= 0 || height <= 0)
        {
            return std::nullopt;
        }
        if (!clamp && (client.x < picture.left || client.x >= picture.right || client.y < picture.top ||
                       client.y >= picture.bottom))
        {
            return std::nullopt;
        }
        // the middle of the pixel under the pointer
        return std::pair{std::clamp((client.x - picture.left + 0.5) / width, 0.0, 1.0),
                         std::clamp((client.y - picture.top + 0.5) / height, 0.0, 1.0)};
    }

    // Where a pressed pointer is, for the finger that follows it: across, the
    // nearest position on the picture; up and down NOT held to the picture
    // (above it the value is below 0), the caller keeps it on the screen.
    std::optional<std::pair<double, double>> video_window::state::pointer_fraction(POINT client) const
    {
        RECT const picture = picture_rectangle();
        LONG const width = picture.right - picture.left;
        LONG const height = picture.bottom - picture.top;
        if (width <= 0 || height <= 0)
        {
            return std::nullopt;
        }
        return std::pair{std::clamp((client.x - picture.left + 0.5) / width, 0.0, 1.0),
                         (client.y - picture.top + 0.5) / height};
    }

    // A press on the picture's bottom band: a swipe up from the bottom (see
    // bottom_swipe_band).  A finger goes down at once on the phone's bottom
    // edge below the pointer, as a press on the top row is a finger on its
    // top edge.  It is the phone's edge gesture (on_edge_pointer), not an
    // ordinary touch.
    void video_window::state::begin_bottom_swipe(POINT client)
    {
        if (!controlling() || pointer_pressed || swiping || left_swiping)
        {
            return;
        }
        RECT const picture = picture_rectangle();
        LONG const height = picture.bottom - picture.top;
        auto const position = picture_fraction(client, true);
        if (height <= 0 || !position)
        {
            return;
        }
        swiping = true;
        swipe_moved = false;
        swipe_from = client;
        pointer_pressed = true;
        if (top_bar)
        {
            top_bar->dismiss(); // the bar is not part of a swipe from the bottom
        }
        // the middle of the picture's last row of pixels
        pointer_position = {position->first, (height - 0.5) / height};
        pointer_moved_at = std::chrono::steady_clock::now();
        SetCapture(window);
        SetTimer(window, pointer_hold_timer_id, pointer_hold_interval_ms, nullptr);
        if (!detached && callbacks.on_edge_pointer)
        {
            callbacks.on_edge_pointer(pointer_action::press, pointer_position.first, pointer_position.second);
        }
    }

    // How far the swipe went up from its press, as a share of the picture's height.
    double video_window::state::bottom_swipe_travel(POINT client) const
    {
        RECT const picture = picture_rectangle();
        LONG const height = picture.bottom - picture.top;
        return height > 0 ? static_cast<double>(swipe_from.y - client.y) / height : 0.0;
    }

    // The pointer moved during a swipe from the bottom.
    void video_window::state::move_bottom_swipe(POINT client)
    {
        if (!swiping)
        {
            return;
        }
        int const still = MulDiv(bottom_swipe_still_dip, static_cast<int>(GetDpiForWindow(window)), 96);
        if (std::abs(swipe_from.y - client.y) > still || std::abs(client.x - swipe_from.x) > still)
        {
            swipe_moved = true; // no tap any more
        }
        // the finger on the edge follows the pointer 1:1: across with it, up
        // from the edge by as much as the pointer went up from its press
        RECT const picture = picture_rectangle();
        LONG const width = picture.right - picture.left;
        LONG const height = picture.bottom - picture.top;
        if (width <= 0 || height <= 0)
        {
            return;
        }
        double const edge = (height - 0.5) / height;
        std::pair<double, double> const position{
            std::clamp((client.x - picture.left + 0.5) / width, 0.0, 1.0),
            std::clamp(edge - bottom_swipe_travel(client), 0.0, edge)};
        if (position != pointer_position)
        {
            pointer_position = position;
            pointer_moved_at = std::chrono::steady_clock::now();
            if (!detached && callbacks.on_edge_pointer)
            {
                callbacks.on_edge_pointer(pointer_action::move, pointer_position.first, pointer_position.second);
            }
        }
    }

    // The button is let go (`released`), or the mouse went elsewhere (empty).
    // The finger on the edge lifts where it is: the phone decides what the
    // swipe was.  A press that hardly moved is a tap where it was pressed.
    void video_window::state::end_bottom_swipe(std::optional<POINT> released)
    {
        if (!std::exchange(swiping, false))
        {
            return;
        }
        if (std::exchange(pointer_pressed, false))
        {
            KillTimer(window, pointer_hold_timer_id);
            if (!detached && callbacks.on_edge_pointer)
            {
                callbacks.on_edge_pointer(pointer_action::release, pointer_position.first, pointer_position.second);
            }
        }
        if (GetCapture() == window)
        {
            ReleaseCapture();
        }
        if (released && !swipe_moved && !detached && callbacks.on_pointer)
        {
            if (auto const position = picture_fraction(swipe_from, true); position)
            {
                callbacks.on_pointer(pointer_action::press, position->first, position->second);
                callbacks.on_pointer(pointer_action::release, position->first, position->second);
            }
        }
    }

    // A press on the picture's left band: a finger on the phone's left edge
    // (see left_swipe_band), the phone's own back gesture.  It is the phone's
    // edge gesture (on_left_edge_pointer: an IndigoDigitizerEvent that names
    // the left edge), not an ordinary touch.
    void video_window::state::begin_left_swipe(POINT client)
    {
        if (!controlling() || pointer_pressed || swiping || left_swiping)
        {
            return;
        }
        RECT const picture = picture_rectangle();
        LONG const width = picture.right - picture.left;
        LONG const height = picture.bottom - picture.top;
        auto const position = picture_fraction(client, true);
        if (width <= 0 || height <= 0 || !position)
        {
            return;
        }
        left_swiping = true;
        left_swipe_moved = false;
        left_swipe_from = client;
        pointer_pressed = true;
        if (top_bar)
        {
            top_bar->dismiss(); // the bar is not part of a swipe from the left
        }
        // just inside the picture's left edge (same start as the scripted back gesture)
        double const left_edge = std::max(0.004, 0.5 / width);
        pointer_position = {left_edge, std::clamp((client.y - picture.top + 0.5) / height, 0.0, 1.0)};
        pointer_moved_at = std::chrono::steady_clock::now();
        SetCapture(window);
        SetTimer(window, pointer_hold_timer_id, pointer_hold_interval_ms, nullptr);
        if (!detached && callbacks.on_left_edge_pointer)
        {
            callbacks.on_left_edge_pointer(pointer_action::press, pointer_position.first, pointer_position.second);
        }
    }

    // How far the swipe went right from its press, as a share of the picture's width.
    double video_window::state::left_swipe_travel(POINT client) const
    {
        RECT const picture = picture_rectangle();
        LONG const width = picture.right - picture.left;
        return width > 0 ? static_cast<double>(client.x - left_swipe_from.x) / width : 0.0;
    }

    // The pointer moved during a swipe from the left.
    void video_window::state::move_left_swipe(POINT client)
    {
        if (!left_swiping)
        {
            return;
        }
        int const still = MulDiv(bottom_swipe_still_dip, static_cast<int>(GetDpiForWindow(window)), 96);
        if (std::abs(left_swipe_from.x - client.x) > still || std::abs(left_swipe_from.y - client.y) > still)
        {
            left_swipe_moved = true; // no tap any more
        }
        // the finger on the edge follows the pointer 1:1: right from the edge
        // by as much as the pointer went right from its press
        RECT const picture = picture_rectangle();
        LONG const width = picture.right - picture.left;
        LONG const height = picture.bottom - picture.top;
        if (width <= 0 || height <= 0)
        {
            return;
        }
        double const edge = std::max(0.004, 0.5 / width);
        std::pair<double, double> const position{
            std::clamp(edge + left_swipe_travel(client), 0.0, 1.0),
            std::clamp((client.y - picture.top + 0.5) / height, 0.0, 1.0)};
        if (position != pointer_position)
        {
            pointer_position = position;
            pointer_moved_at = std::chrono::steady_clock::now();
            if (!detached && callbacks.on_left_edge_pointer)
            {
                callbacks.on_left_edge_pointer(pointer_action::move, pointer_position.first, pointer_position.second);
            }
        }
    }

    // The button is let go (`released`), or the mouse went elsewhere (empty).
    // The finger on the edge lifts where it is: the phone decides what the
    // swipe was.  A press that hardly moved is a tap where it was pressed.
    void video_window::state::end_left_swipe(std::optional<POINT> released)
    {
        if (!std::exchange(left_swiping, false))
        {
            return;
        }
        if (std::exchange(pointer_pressed, false))
        {
            KillTimer(window, pointer_hold_timer_id);
            if (!detached && callbacks.on_left_edge_pointer)
            {
                callbacks.on_left_edge_pointer(pointer_action::release, pointer_position.first, pointer_position.second);
            }
        }
        if (GetCapture() == window)
        {
            ReleaseCapture();
        }
        if (released && !std::exchange(left_swipe_moved, false) && !detached && callbacks.on_pointer)
        {
            if (auto const position = picture_fraction(left_swipe_from, true); position)
            {
                callbacks.on_pointer(pointer_action::press, position->first, position->second);
                callbacks.on_pointer(pointer_action::release, position->first, position->second);
            }
        }
    }

    // Nothing stays pressed on the phone: the finger lifts, the keys are released.
    void video_window::state::release_remote_input()
    {
        end_bottom_swipe(std::nullopt);
        end_left_swipe(std::nullopt);
        if (std::exchange(pointer_pressed, false))
        {
            KillTimer(window, pointer_hold_timer_id);
            if (GetCapture() == window)
            {
                ReleaseCapture();
            }
            if (!detached && callbacks.on_pointer)
            {
                callbacks.on_pointer(pointer_action::release, pointer_position.first, pointer_position.second);
            }
        }
        if (!held_keys.empty())
        {
            held_keys.clear();
            if (!detached && callbacks.on_keys)
            {
                callbacks.on_keys(held_keys);
            }
        }
    }

    // Remote control became ready or ended (UI thread).
    void video_window::state::apply_remote_control()
    {
        bool const ready = control_ready.load();
        if (!ready)
        {
            release_remote_input();
        }
        if (window != nullptr && ready != input_method_detached)
        {
            ImmAssociateContextEx(window, nullptr, ready ? 0 : IACE_DEFAULT);
            input_method_detached = ready;
        }
        if (overlay)
        {
            overlay->hide(); // the top bar appears when the pointer comes near the top
        }
        refresh_overlay();
        update_dim();
    }

    // A slight darkening of the picture while the phone is controlled and
    // another window has the keys: input goes nowhere then.
    void video_window::state::update_dim()
    {
        if (dim_window == nullptr)
        {
            return;
        }
        // While the user drags or resizes the window (a modal loop, the window
        // is usually not the active one then) the layer stays away: moving it
        // along with every step of the loop is what made the drag lag.  It
        // comes back when the loop ends (WM_EXITSIZEMOVE).
        bool const show = is_visible.load() && controlling() && !window_active && !size_move_loop &&
                          (quick_input_window == nullptr || IsWindowVisible(quick_input_window) == FALSE);
        if (!show)
        {
            if (IsWindowVisible(dim_window) != FALSE)
            {
                ShowWindow(dim_window, SW_HIDE);
            }
            return;
        }
        RECT client{};
        GetClientRect(window, &client);
        POINT origin{0, 0};
        ClientToScreen(window, &origin);
        RECT current{};
        if (IsWindowVisible(dim_window) != FALSE && GetWindowRect(dim_window, &current) != FALSE &&
            current.left == origin.x && current.top == origin.y && current.right - current.left == client.right &&
            current.bottom - current.top == client.bottom)
        {
            return; // already there: a move of the window that changed nothing visible
        }
        // the same corners as the window under it, so the darkening does not
        // paint square corners outside them
        bool const rounded = !is_fullscreen.load() && IsZoomed(window) == FALSE;
        double const ratio = rounded ? corner_ratio() : 0.0;
        shape_like_phone(dim_window, rounded ? client.right : 0, rounded ? client.bottom : 0, ratio);
        SetWindowPos(dim_window, nullptr, origin.x, origin.y, client.right, client.bottom,
                     SWP_NOACTIVATE | SWP_NOZORDER | SWP_SHOWWINDOW);
    }

    void video_window::state::destroy_dim()
    {
        destroy_quick_input();
        if (dim_window != nullptr)
        {
            DestroyWindow(dim_window);
            dim_window = nullptr;
        }
    }

    LRESULT CALLBACK video_window::state::quick_input_edit_proc(HWND edit, UINT message, WPARAM wparam, LPARAM lparam)
    {
        auto *const owner = reinterpret_cast<video_window::state *>(GetWindowLongPtrW(edit, GWLP_USERDATA));
        if (owner != nullptr)
        {
            if (message == WM_KEYDOWN && wparam == VK_RETURN)
            {
                owner->close_quick_input(true);
                return 0;
            }
            if (message == WM_KEYDOWN && wparam == VK_ESCAPE)
            {
                owner->close_quick_input(false);
                return 0;
            }
            if (message == WM_CHAR && (wparam == VK_RETURN || wparam == VK_ESCAPE))
            {
                return 0; // suppress system beep
            }
            if (owner->quick_input_edit_orig_proc != nullptr)
            {
                return CallWindowProcW(owner->quick_input_edit_orig_proc, edit, message, wparam, lparam);
            }
        }
        return DefWindowProcW(edit, message, wparam, lparam);
    }

    LRESULT CALLBACK video_window::state::quick_input_wnd_proc(HWND hwnd, UINT message, WPARAM wparam, LPARAM lparam)
    {
        auto *const owner = reinterpret_cast<video_window::state *>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
        if (message == WM_ACTIVATE && LOWORD(wparam) == WA_INACTIVE && owner != nullptr)
        {
            if (IsWindowVisible(hwnd) != FALSE)
            {
                owner->close_quick_input(false);
            }
            return 0;
        }
        if (message == WM_CTLCOLOREDIT)
        {
            HDC const hdc = reinterpret_cast<HDC>(wparam);
            SetTextColor(hdc, RGB(24, 24, 27));
            SetBkColor(hdc, RGB(255, 255, 255));
            return reinterpret_cast<LRESULT>(GetStockObject(WHITE_BRUSH));
        }
        return DefWindowProcW(hwnd, message, wparam, lparam);
    }

    void video_window::state::open_quick_input()
    {
        if (window == nullptr || !controlling())
        {
            return;
        }
        int const dpi = static_cast<int>(GetDpiForWindow(window));
        int const pad = MulDiv(10, dpi, 96);
        int const bar_h = MulDiv(40, dpi, 96);

        if (quick_input_window == nullptr)
        {
            static wchar_t const class_name[] = L"uxplay_quick_input";
            WNDCLASSEXW wc{};
            wc.cbSize = sizeof(wc);
            wc.lpfnWndProc = quick_input_wnd_proc;
            wc.hInstance = GetModuleHandleW(nullptr);
            wc.hCursor = LoadCursorW(nullptr, IDC_IBEAM);
            wc.hbrBackground = static_cast<HBRUSH>(GetStockObject(WHITE_BRUSH));
            wc.lpszClassName = class_name;
            RegisterClassExW(&wc);

            quick_input_window = CreateWindowExW(WS_EX_TOOLWINDOW | WS_EX_TOPMOST, class_name, L"",
                                                 WS_POPUP, 0, 0, 200, bar_h, window, nullptr,
                                                 GetModuleHandleW(nullptr), nullptr);
            if (quick_input_window == nullptr)
            {
                return;
            }
            SetWindowLongPtrW(quick_input_window, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(this));
            DWORD const round_corners = 2; // DWMWCP_ROUND
            DwmSetWindowAttribute(quick_input_window, 33 /* DWMWA_WINDOW_CORNER_PREFERENCE */, &round_corners,
                                  sizeof(round_corners));

            quick_input_edit = CreateWindowExW(0, L"EDIT", L"",
                                               WS_CHILD | WS_VISIBLE | ES_LEFT | ES_AUTOHSCROLL, 0, 0, 180, 24,
                                               quick_input_window, nullptr, GetModuleHandleW(nullptr), nullptr);
            if (quick_input_edit != nullptr)
            {
                SetWindowLongPtrW(quick_input_edit, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(this));
                quick_input_edit_orig_proc = reinterpret_cast<WNDPROC>(
                    SetWindowLongPtrW(quick_input_edit, GWLP_WNDPROC,
                                      reinterpret_cast<LONG_PTR>(quick_input_edit_proc)));
                quick_input_font = CreateFontW(-MulDiv(15, dpi, 96), 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE,
                                               DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
                                               CLEARTYPE_QUALITY, DEFAULT_PITCH | FF_SWISS, L"Microsoft YaHei UI");
                if (quick_input_font != nullptr)
                {
                    SendMessageW(quick_input_edit, WM_SETFONT, reinterpret_cast<WPARAM>(quick_input_font), TRUE);
                }
            }
        }

        RECT win_rect{};
        GetWindowRect(window, &win_rect);
        int const win_w = win_rect.right - win_rect.left;
        int const bar_w = std::max(MulDiv(220, dpi, 96), win_w - pad * 2);
        int const bar_x = win_rect.left + (win_w - bar_w) / 2;
        int const bar_y = win_rect.bottom - bar_h - pad;

        SetWindowPos(quick_input_window, HWND_TOPMOST, bar_x, bar_y, bar_w, bar_h, SWP_SHOWWINDOW);
        if (quick_input_edit != nullptr)
        {
            int const edit_h = MulDiv(24, dpi, 96);
            int const edit_y = (bar_h - edit_h) / 2;
            MoveWindow(quick_input_edit, pad, edit_y, bar_w - pad * 2, edit_h, TRUE);
            SetWindowTextW(quick_input_edit, L"");
            SetForegroundWindow(quick_input_window);
            SetFocus(quick_input_edit);
        }
        update_dim();
    }

    void video_window::state::close_quick_input(bool submit)
    {
        if (quick_input_window == nullptr || IsWindowVisible(quick_input_window) == FALSE)
        {
            return;
        }
        std::wstring text;
        if (submit && quick_input_edit != nullptr)
        {
            int const len = GetWindowTextLengthW(quick_input_edit);
            if (len > 0)
            {
                text.resize(static_cast<std::size_t>(len) + 1);
                int const copied = GetWindowTextW(quick_input_edit, text.data(), len + 1);
                text.resize(static_cast<std::size_t>(std::max(0, copied)));
            }
        }
        ShowWindow(quick_input_window, SW_HIDE);
        if (window != nullptr)
        {
            SetForegroundWindow(window);
            SetFocus(window);
        }
        if (submit && !text.empty() && !detached && callbacks.on_text)
        {
            callbacks.on_text(text);
        }
        update_dim();
    }

    void video_window::state::destroy_quick_input()
    {
        if (quick_input_window != nullptr)
        {
            DestroyWindow(quick_input_window);
            quick_input_window = nullptr;
            quick_input_edit = nullptr;
            quick_input_edit_orig_proc = nullptr;
        }
        if (quick_input_font != nullptr)
        {
            DeleteObject(quick_input_font);
            quick_input_font = nullptr;
        }
    }

    // A key while the phone is controlled.  True: it went to the phone (or is
    // one a phone has no use for) and the window does nothing with it.
    bool video_window::state::control_key(bool pressed, WPARAM key, LPARAM details)
    {
        auto const scan_code = static_cast<unsigned>((details >> 16) & 0xFF);
        bool const extended = (details & (1 << 24)) != 0;
        std::optional<std::uint8_t> usage = keyboard_usage(scan_code, extended);
        // Ctrl acts as Command: Ctrl+C, Ctrl+V and the like do on the phone
        // what they do on this PC
        if (usage && *usage == 0xE0)
        {
            usage = std::uint8_t{0xE3};
        }
        else if (usage && *usage == 0xE4)
        {
            usage = std::uint8_t{0xE7};
        }
        auto const send_held = [this]
        {
            if (detached || !callbacks.on_keys)
            {
                return;
            }
            // Control + Space is the phone's "next input source": while Space
            // is down, Ctrl is sent as Control and not as Command
            if (std::ranges::contains(held_keys, std::uint8_t{0x2C}))
            {
                std::vector<std::uint8_t> sent = held_keys;
                std::ranges::replace(sent, std::uint8_t{0xE3}, std::uint8_t{0xE0});
                std::ranges::replace(sent, std::uint8_t{0xE7}, std::uint8_t{0xE4});
                callbacks.on_keys(sent);
            }
            else
            {
                callbacks.on_keys(held_keys);
            }
        };
        // A key that is down on the phone is released there, whatever the
        // window has become since it went down (full screen, say): no key
        // stays held on the phone because its release turned into a window key.
        if (!pressed && usage)
        {
            if (auto const held = std::ranges::find(held_keys, *usage); held != held_keys.end())
            {
                held_keys.erase(held);
                send_held();
                return true;
            }
        }
        bool const alt_down = (details & (1 << 29)) != 0;
        if (key == VK_F2 || key == VK_F8 || key == VK_F9 || key == VK_F11 || (key == VK_ESCAPE && is_fullscreen.load()) ||
            (alt_down && (key == VK_RETURN || key == VK_F4 || key == VK_SPACE)))
        {
            return false; // the window's own keys
        }
        // Ctrl + 1 / 2 / 3 (Command on the phone): Home, App Switcher, Spotlight.
        // The auto-repeat of a held key is swallowed too: it must not type the
        // digit on the phone.
        if ((GetKeyState(VK_CONTROL) < 0) && (key == '1' || key == '2' || key == '3'))
        {
            if (pressed && (details & (1 << 30)) == 0)
            {
                if (!held_keys.empty())
                {
                    held_keys.clear();
                    send_held();
                }
                if (key == '1' && !detached && callbacks.on_home_button)
                {
                    callbacks.on_home_button();
                }
                else if (key == '2' && !detached && callbacks.on_app_switcher)
                {
                    callbacks.on_app_switcher();
                }
                else if (key == '3' && !detached && callbacks.on_tap)
                {
                    std::array<std::uint8_t, 2> const command_space{0xE3, 0x2C}; // Command + Space
                    callbacks.on_tap(command_space);
                }
            }
            return true;
        }
        // Ctrl + '=' / '-' / '0' (Command + / - / 0 in macOS iPhone Mirroring):
        // Larger, Smaller, Default window size.
        if ((GetKeyState(VK_CONTROL) < 0) &&
            (key == VK_OEM_PLUS || key == VK_ADD || key == VK_OEM_MINUS || key == VK_SUBTRACT || key == '0' ||
             key == VK_NUMPAD0))
        {
            if (pressed && (details & (1 << 30)) == 0)
            {
                if (!held_keys.empty())
                {
                    held_keys.clear();
                    send_held();
                }
                int const dir = (key == VK_OEM_PLUS || key == VK_ADD)       ? 1
                                : (key == VK_OEM_MINUS || key == VK_SUBTRACT) ? -1
                                                                              : 0;
                step_window_size(dir);
            }
            return true;
        }
        // Page Up / Page Down, the Up / Down arrows (no modifier needed: a
        // feed like Douyin's wants the vertical swipe, not a literal key few
        // apps act on), the Left / Right arrows (back / forward: the phone's
        // own left-edge / right-edge gesture), and Alt + Left / Right flick
        // PageUp / PageDown and Alt + arrow keys flick / navigate the phone;
        // plain arrow keys go straight to the phone as HID keys so they select
        // IME candidates and move the text cursor while typing.
        std::optional<swipe_action> flick;
        if (key == VK_NEXT || (alt_down && key == VK_DOWN))
        {
            flick = swipe_action::next_below;
        }
        else if (key == VK_PRIOR || (alt_down && key == VK_UP))
        {
            flick = swipe_action::previous_above;
        }
        else if (alt_down && key == VK_RIGHT)
        {
            flick = swipe_action::forward;
        }
        else if (alt_down && key == VK_LEFT)
        {
            flick = swipe_action::back;
        }
        if (flick)
        {
            bool const repeated = (details & (1 << 30)) != 0;
            if (pressed && !repeated && !detached && callbacks.on_swipe)
            {
                POINT pointer{};
                GetCursorPos(&pointer);
                ScreenToClient(window, &pointer);
                std::pair<double, double> const around =
                    picture_fraction(pointer, false).value_or(std::pair{0.5, 0.5});
                callbacks.on_swipe(*flick, around.first, around.second);
            }
            return true;
        }
        if (!usage || !pressed)
        {
            return true; // no key of a phone, or the release of one that never went there
        }
        if (std::ranges::contains(held_keys, *usage))
        {
            return true; // the keyboard's auto-repeat: the phone repeats by itself
        }
        held_keys.push_back(*usage);
        send_held();
        return true;
    }

    // Arms the hand-drawn crop: the next drag on the picture frames the part
    // to show.  The window title carries the hint while it is armed.
    void video_window::state::begin_framing()
    {
        if (framing || !is_visible.load() || video_width <= 0 || video_height <= 0 || IsIconic(window))
        {
            return;
        }
        release_remote_input(); // the mouse frames from here on
        framing = true;
        framing_drag = false;
        bring_to_front(window);
        apply_always_on_top();
        if (overlay)
        {
            overlay->hide(); // the control bar would take the clicks at the bottom
        }
        refresh_overlay(); // the title bar and the bottom bar would take the clicks too
        show_cursor_again();
        KillTimer(window, cursor_timer_id);
        SetWindowTextW(window, std::wstring{ui_string(ui_text::crop_select_hint)}.c_str());
        SetCursor(LoadCursorW(nullptr, IDC_CROSS));
    }

    void video_window::state::hide_frame()
    {
        for (HWND const edge : frame_edges)
        {
            if (edge != nullptr)
            {
                ShowWindow(edge, SW_HIDE);
            }
        }
    }

    // Leaves framing without a selection (also called when there is none).
    void video_window::state::end_framing()
    {
        if (!framing)
        {
            return;
        }
        framing = false;
        if (std::exchange(framing_drag, false) && GetCapture() == window)
        {
            ReleaseCapture();
        }
        hide_frame();
        std::wstring title;
        {
            std::scoped_lock lock{text_mutex};
            title = pending_title;
        }
        SetWindowTextW(window, title.c_str());
        refresh_overlay(); // the title bar and the bottom bar come back
        SetCursor(LoadCursorW(nullptr, IDC_ARROW));
    }

    // Shows the frame between frame_anchor and frame_corner (client
    // coordinates); the edge windows are created the first time.
    void video_window::state::update_frame()
    {
        RECT selection{std::min(frame_anchor.x, frame_corner.x), std::min(frame_anchor.y, frame_corner.y),
                       std::max(frame_anchor.x, frame_corner.x), std::max(frame_anchor.y, frame_corner.y)};
        POINT origin{0, 0};
        ClientToScreen(window, &origin);
        OffsetRect(&selection, origin.x, origin.y);
        HINSTANCE const instance = GetModuleHandleW(nullptr);
        int const dpi = static_cast<int>(GetDpiForWindow(window));
        int const dark = std::max(1, MulDiv(frame_dark_thickness, dpi, 96));
        for (int ring = 0; ring < 2; ++ring)
        {
            // ring 0: light, just inside the selection; ring 1: dark, around it
            int const thickness = ring == 0 ? std::max(1, MulDiv(frame_light_thickness, dpi, 96)) : dark;
            RECT outer = selection;
            if (ring == 1)
            {
                InflateRect(&outer, dark, dark);
            }
            std::array<RECT, 4> const places{
                RECT{outer.left, outer.top, outer.right, outer.top + thickness},
                RECT{outer.left, outer.bottom - thickness, outer.right, outer.bottom},
                RECT{outer.left, outer.top, outer.left + thickness, outer.bottom},
                RECT{outer.right - thickness, outer.top, outer.right, outer.bottom}};
            for (std::size_t side = 0; side < places.size(); ++side)
            {
                HWND &edge = frame_edges[static_cast<std::size_t>(ring) * 4 + side];
                if (edge == nullptr)
                {
                    edge = CreateWindowExW(WS_EX_LAYERED | WS_EX_TRANSPARENT | WS_EX_NOACTIVATE | WS_EX_TOOLWINDOW,
                                           ring == 0 ? frame_light_class_name : frame_dark_class_name, L"", WS_POPUP,
                                           0, 0, 1, 1, window, nullptr, instance, nullptr);
                    if (edge == nullptr)
                    {
                        // the selection still works, only its outline is missing
                        if (!std::exchange(frame_failure_logged, true))
                        {
                            log::warning("crop frame: {}",
                                         make_win32_failure("CreateWindowExW", GetLastError()).describe());
                        }
                        continue;
                    }
                    SetLayeredWindowAttributes(edge, 0, 255, LWA_ALPHA);
                }
                RECT const &place = places[side];
                SetWindowPos(edge, HWND_TOP, place.left, place.top,
                             std::max(static_cast<int>(place.right - place.left), 1),
                             std::max(static_cast<int>(place.bottom - place.top), 1),
                             SWP_NOACTIVATE | SWP_SHOWWINDOW);
            }
        }
    }

    // The button was released: reports the framed part as fractions of the
    // picture shown.  A frame that is too small is a click: framing stays
    // armed for another try (Esc or the right button leaves it).
    void video_window::state::finish_framing()
    {
        framing_drag = false;
        if (GetCapture() == window)
        {
            ReleaseCapture();
        }
        hide_frame();
        RECT const picture = picture_rectangle();
        double const picture_width = picture.right - picture.left;
        double const picture_height = picture.bottom - picture.top;
        if (picture_width <= 0.0 || picture_height <= 0.0)
        {
            return;
        }
        LONG const left = std::clamp(std::min(frame_anchor.x, frame_corner.x), picture.left, picture.right);
        LONG const right = std::clamp(std::max(frame_anchor.x, frame_corner.x), picture.left, picture.right);
        LONG const top = std::clamp(std::min(frame_anchor.y, frame_corner.y), picture.top, picture.bottom);
        LONG const bottom = std::clamp(std::max(frame_anchor.y, frame_corner.y), picture.top, picture.bottom);
        int const smallest = MulDiv(smallest_selection_edge, static_cast<int>(GetDpiForWindow(window)), 96);
        if (right - left < smallest || bottom - top < smallest ||
            right - left < picture_width * smallest_selection_fraction ||
            bottom - top < picture_height * smallest_selection_fraction)
        {
            return;
        }
        fraction_region selection;
        selection.left = (left - picture.left) / picture_width;
        selection.right = (right - picture.left) / picture_width;
        selection.top = (top - picture.top) / picture_height;
        selection.bottom = (bottom - picture.top) / picture_height;
        end_framing();
        if (!detached && callbacks.on_crop_selected)
        {
            callbacks.on_crop_selected(selection);
        }
    }

    // Sizes and places the window for the current video.  keep_center: stay
    // where the window is (rotation, leaving fullscreen); otherwise use the
    // position remembered from the previous run, or the middle of the
    // primary monitor's work area.
    void video_window::state::place_for_video(bool keep_center)
    {
        if (video_width <= 0 || video_height <= 0)
        {
            return;
        }
        placement_pending = false;
        POINT center{};
        HMONITOR monitor = nullptr;
        if (keep_center)
        {
            RECT current{};
            GetWindowRect(window, &current);
            center = POINT{(current.left + current.right) / 2, (current.top + current.bottom) / 2};
            monitor = MonitorFromWindow(window, MONITOR_DEFAULTTONEAREST);
        }
        else if (remembered_center)
        {
            center = *remembered_center;
            // a monitor that is gone: the nearest remaining one
            monitor = MonitorFromPoint(center, MONITOR_DEFAULTTONEAREST);
        }
        else
        {
            monitor = MonitorFromWindow(window, MONITOR_DEFAULTTOPRIMARY);
            RECT const area = monitor_rect(monitor, true);
            center = POINT{(area.left + area.right) / 2, (area.top + area.bottom) / 2};
        }
        RECT const work = monitor_rect(monitor, true);
        double const work_width = work.right - work.left;
        double const work_height = work.bottom - work.top;
        if (work_width <= 0.0 || work_height <= 0.0)
        {
            return;
        }

        bool const landscape = video_width > video_height;
        auto const style = static_cast<DWORD>(GetWindowLongPtrW(window, GWL_STYLE));
        placing = true;
        // the frame depends on the DPI of the monitor the window lands on:
        // when the move changes it, size once more with the new DPI
        for (int attempt = 0; attempt < 2; ++attempt)
        {
            UINT const dpi = GetDpiForWindow(window);
            // the hover frosted shell wraps above (bars) and around left, right
            // and bottom (pad): keep room for it inside the monitor work area
            int const bars = MulDiv(chrome_bar_height_dip, static_cast<int>(dpi), 96);
            int const pad = MulDiv(chrome_frame_pad_dip, static_cast<int>(dpi), 96);
            double const picture_width_limit = std::max(work_width - 2.0 * pad, 1.0);
            double const picture_height_limit = std::max(work_height - bars - pad, 1.0);
            double scale = 0.0;
            if (landscape)
            {
                double const fraction = landscape_fraction.value_or(landscape_width_fraction);
                double target_width = picture_width_limit * fraction;
                if (!landscape_fraction)
                {
                    target_width = std::max(target_width, landscape_minimum_width * dpi / 96.0);
                }
                scale = target_width / video_width;
            }
            else
            {
                scale = picture_height_limit * portrait_fraction.value_or(portrait_height_fraction) / video_height;
            }
            scale = std::min({scale, picture_width_limit * largest_fraction / video_width,
                              picture_height_limit * largest_fraction / video_height});
            RECT client{0, 0, static_cast<LONG>(std::lround(video_width * scale)),
                        static_cast<LONG>(std::lround(video_height * scale))};
            if ((style & WS_CAPTION) == WS_CAPTION)
            {
                AdjustWindowRectExForDpi(&client, style, FALSE, 0, dpi);
            }
            int const outer_width = client.right - client.left;
            int const outer_height = client.bottom - client.top;
            int const min_left = static_cast<int>(work.left) + pad;
            int const max_left = std::max(min_left, static_cast<int>(work.right) - outer_width - pad);
            int const left = std::clamp(static_cast<int>(center.x) - outer_width / 2, min_left, max_left);
            int const min_top = static_cast<int>(work.top) + bars;
            int const max_top = std::max(min_top, static_cast<int>(work.bottom) - outer_height - pad);
            int const top = std::clamp(static_cast<int>(center.y) - outer_height / 2, min_top, max_top);
            SetWindowPos(window, nullptr, left, top, outer_width, outer_height, SWP_NOZORDER | SWP_NOACTIVATE);
            if (GetDpiForWindow(window) == dpi)
            {
                break;
            }
        }
        placing = false;
    }

    // macOS iPhone Mirroring size shortcuts: Ctrl+ (Larger), Ctrl- (Smaller), Ctrl+0 (Default).
    void video_window::state::step_window_size(int direction)
    {
        if (is_fullscreen.load() || IsZoomed(window) != FALSE || IsIconic(window) != FALSE || video_width <= 0 ||
            video_height <= 0)
        {
            return;
        }
        constexpr double step = 0.08;
        if (video_width > video_height)
        {
            if (direction == 0)
            {
                landscape_fraction.reset();
            }
            else
            {
                double const current = landscape_fraction.value_or(landscape_width_fraction);
                landscape_fraction = std::clamp(current + direction * step, smallest_fraction, largest_fraction);
            }
        }
        else
        {
            if (direction == 0)
            {
                portrait_fraction.reset();
            }
            else
            {
                double const current = portrait_fraction.value_or(portrait_height_fraction);
                portrait_fraction = std::clamp(current + direction * step, smallest_fraction, largest_fraction);
            }
        }
        place_for_video(true);
        remember_placement(true);
        owner_changed_overlays();
        update_dim();
    }

    // Whether a client point lies on the window's hover border (top title strip,
    // outer bezel margin, or outside the iPhone's four rounded corners).
    bool video_window::state::point_on_hover_border(POINT client_pt) const
    {
        RECT client{};
        GetClientRect(window, &client);
        if (client_pt.x < 0 || client_pt.x >= client.right || client_pt.y < 0 || client_pt.y >= client.bottom)
        {
            return false;
        }
        int const dpi = static_cast<int>(GetDpiForWindow(window));
        int const top_band = MulDiv(chrome_bar_height_dip, dpi, 96);
        int const side_band = std::max(6, MulDiv(8, dpi, 96));
        if (client_pt.y < top_band || client_pt.x < side_band || client_pt.x >= client.right - side_band ||
            client_pt.y >= client.bottom - side_band)
        {
            return true;
        }
        // Check if inside one of the four rounded corner triangles (outside the phone curve).
        bool const rounded = !is_fullscreen.load() && IsZoomed(window) == FALSE;
        if (rounded)
        {
            std::wstring model;
            {
                std::scoped_lock lock{text_mutex};
                model = device_model;
            }
            double const ratio = device_corner_ratio(model);
            double const radius = std::min(client.right, client.bottom) * ratio;
            if (radius > 1.0)
            {
                double const half_w = client.right * 0.5;
                double const half_h = client.bottom * 0.5;
                double const dx = std::max(std::abs(client_pt.x + 0.5 - half_w) - (half_w - radius), 0.0);
                double const dy = std::max(std::abs(client_pt.y + 0.5 - half_h) - (half_h - radius), 0.0);
                if (dx * dx + dy * dy >= (radius - 2.0) * (radius - 2.0))
                {
                    return true;
                }
            }
        }
        return false;
    }

    // Whether the screen pointer currently lies over the hover frosted outer
    // shell (the top title bar or the frosted border around all four sides).
    bool video_window::state::cursor_on_top_bar() const
    {
        POINT cursor{};
        GetCursorPos(&cursor);
        POINT origin{0, 0};
        ClientToScreen(window, &origin);
        RECT client{};
        GetClientRect(window, &client);
        int const dpi = static_cast<int>(GetDpiForWindow(window));
        int const bar = MulDiv(chrome_bar_height_dip, dpi, 96);
        int const pad = MulDiv(chrome_frame_pad_dip, dpi, 96);
        MONITORINFO info{};
        info.cbSize = sizeof(info);
        bool const have_monitor = GetMonitorInfoW(MonitorFromWindow(window, MONITOR_DEFAULTTONEAREST), &info) != FALSE;
        bool const strip_only = IsZoomed(window) != FALSE || (have_monitor && origin.y - bar < info.rcMonitor.top);
        if (strip_only)
        {
            int const top = have_monitor ? std::max(origin.y, info.rcMonitor.top) : origin.y;
            return cursor.x >= origin.x && cursor.x < origin.x + client.right && cursor.y >= top &&
                   cursor.y < top + bar;
        }
        bool const in_outer = cursor.x >= origin.x - pad && cursor.x < origin.x + client.right + pad &&
                              cursor.y >= origin.y - bar && cursor.y < origin.y + client.bottom + pad;
        if (!in_outer)
        {
            return false;
        }
        bool const in_owner = cursor.x >= origin.x && cursor.x < origin.x + client.right && cursor.y >= origin.y &&
                              cursor.y < origin.y + client.bottom;
        if (!in_owner)
        {
            return true; // on the frosted top bar or outer left/right/bottom frosted frame
        }
        return point_on_hover_border(POINT{cursor.x - origin.x, cursor.y - origin.y});
    }

    // WM_SIZING: the client area keeps the video's aspect ratio, so the
    // window hugs the picture instead of growing black bars.
    void video_window::state::constrain_to_video_aspect(WPARAM edge, RECT &outer) const
    {
        if (video_width <= 0 || video_height <= 0)
        {
            return;
        }
        UINT const dpi = GetDpiForWindow(window);
        RECT frame{};
        DWORD const style = static_cast<DWORD>(GetWindowLongPtrW(window, GWL_STYLE));
        if ((style & WS_CAPTION) == WS_CAPTION)
        {
            AdjustWindowRectExForDpi(&frame, style, FALSE, 0, dpi);
        }
        int const frame_width = frame.right - frame.left;
        int const frame_height = frame.bottom - frame.top;
        double const aspect = static_cast<double>(video_width) / video_height;
        int const minimum_edge = MulDiv(minimum_client_edge, static_cast<int>(dpi), 96);
        int const client_width_now = std::max(static_cast<int>(outer.right - outer.left) - frame_width, 1);
        int const client_height_now = std::max(static_cast<int>(outer.bottom - outer.top) - frame_height, 1);

        bool const height_leads = edge == WMSZ_TOP || edge == WMSZ_BOTTOM;
        int picture_width = client_width_now;
        int picture_height = client_height_now;
        if (height_leads)
        {
            picture_width = static_cast<int>(std::lround(picture_height * aspect));
        }
        else
        {
            picture_height = static_cast<int>(std::lround(picture_width / aspect));
        }
        // the shorter edge of the picture decides the minimum size
        if (std::min(picture_width, picture_height) < minimum_edge)
        {
            if (aspect >= 1.0)
            {
                picture_height = minimum_edge;
                picture_width = static_cast<int>(std::lround(picture_height * aspect));
            }
            else
            {
                picture_width = minimum_edge;
                picture_height = static_cast<int>(std::lround(picture_width / aspect));
            }
        }
        int const client_width = picture_width;
        int const client_height = picture_height;
        int const outer_width = client_width + frame_width;
        int const outer_height = client_height + frame_height;
        // the edge or corner being dragged moves; the opposite one stays
        bool const left_moves = edge == WMSZ_LEFT || edge == WMSZ_TOPLEFT || edge == WMSZ_BOTTOMLEFT;
        bool const top_moves = edge == WMSZ_TOP || edge == WMSZ_TOPLEFT || edge == WMSZ_TOPRIGHT;
        if (left_moves)
        {
            outer.left = outer.right - outer_width;
        }
        else
        {
            outer.right = outer.left + outer_width;
        }
        if (top_moves)
        {
            outer.top = outer.bottom - outer_height;
        }
        else
        {
            outer.bottom = outer.top + outer_height;
        }
    }

    // After the user moved or resized the window: the position, and a size
    // chosen by hand for this orientation, are remembered (also for the next
    // run).
    void video_window::state::remember_placement(bool size_changed)
    {
        if (is_fullscreen.load() || IsZoomed(window) || IsIconic(window) || video_width <= 0 || video_height <= 0)
        {
            return;
        }
        RECT outer{};
        RECT client{};
        if (!GetWindowRect(window, &outer) || !GetClientRect(window, &client))
        {
            return;
        }
        POINT const center{(outer.left + outer.right) / 2, (outer.top + outer.bottom) / 2};
        remembered_center = center;
        store_number(setting_center_x, std::bit_cast<std::uint32_t>(static_cast<std::int32_t>(center.x)));
        store_number(setting_center_y, std::bit_cast<std::uint32_t>(static_cast<std::int32_t>(center.y)));
        if (!size_changed)
        {
            return;
        }
        RECT const work = monitor_rect(MonitorFromWindow(window, MONITOR_DEFAULTTONEAREST), true);
        double const work_width = work.right - work.left;
        double const work_height = work.bottom - work.top;
        if (work_width <= 0.0 || work_height <= 0.0)
        {
            return;
        }
        if (video_width > video_height)
        {
            landscape_fraction =
                std::clamp((client.right - client.left) / work_width, smallest_fraction, largest_fraction);
            store_number(setting_landscape_size,
                         static_cast<std::uint32_t>(std::lround(*landscape_fraction * 1000.0)));
        }
        else
        {
            // the work area keeps room for the top bar and bottom frosted rim
            // (the same share place_for_video takes of it)
            double const picture_height = std::max(1.0 * (client.bottom - client.top), 1.0);
            int const pad = MulDiv(chrome_frame_pad_dip, static_cast<int>(GetDpiForWindow(window)), 96);
            double const picture_height_limit = std::max(work_height - 1.0 * chrome_bar_pixels(window) - pad, 1.0);
            portrait_fraction = std::clamp(picture_height / picture_height_limit, smallest_fraction, largest_fraction);
            store_number(setting_portrait_size,
                         static_cast<std::uint32_t>(std::lround(*portrait_fraction * 1000.0)));
        }
    }

    // Window memory of the previous run; values outside their valid range are
    // ignored (the defaults apply).
    void video_window::state::load_window_memory()
    {
        auto const fraction = [](std::wstring_view name) -> std::optional<double>
        {
            std::optional<std::uint32_t> const permille = stored_number(name);
            if (!permille || *permille < smallest_fraction * 1000.0 || *permille > largest_fraction * 1000.0)
            {
                return std::nullopt;
            }
            return *permille / 1000.0;
        };
        landscape_fraction = fraction(setting_landscape_size);
        portrait_fraction = fraction(setting_portrait_size);
        std::optional<std::uint32_t> const center_x = stored_number(setting_center_x);
        std::optional<std::uint32_t> const center_y = stored_number(setting_center_y);
        if (center_x && center_y)
        {
            POINT const center{std::bit_cast<std::int32_t>(*center_x), std::bit_cast<std::int32_t>(*center_y)};
            // only a point that is still on a monitor
            if (MonitorFromPoint(center, MONITOR_DEFAULTTONULL) != nullptr)
            {
                remembered_center = center;
            }
        }
        always_on_top.store(stored_number(setting_always_on_top).value_or(0) != 0);
    }

    void video_window::state::apply_always_on_top()
    {
        SetWindowPos(window, always_on_top.load() ? HWND_TOPMOST : HWND_NOTOPMOST, 0, 0, 0, 0,
                     SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
        if (top_bar)
        {
            top_bar->owner_changed();
        }
    }

    // The display and the PC stay awake only while the window shows a stream
    // that is still delivering pictures (not for a kept last frame).
    void video_window::state::apply_keep_awake()
    {
        bool const awake = is_visible.load() && stream_active.load();
        SetThreadExecutionState(awake ? (ES_CONTINUOUS | ES_DISPLAY_REQUIRED | ES_SYSTEM_REQUIRED) : ES_CONTINUOUS);
    }

    void video_window::state::add_tray_icon()
    {
        if (!tray_wanted)
        {
            return;
        }
        NOTIFYICONDATAW data{};
        data.cbSize = sizeof(data);
        data.hWnd = window;
        data.uID = tray_icon_id;
        data.uFlags = NIF_ICON | NIF_TIP | NIF_MESSAGE | NIF_SHOWTIP;
        data.uCallbackMessage = message_tray_callback;
        data.hIcon = static_cast<HICON>(LoadImageW(GetModuleHandleW(nullptr), MAKEINTRESOURCEW(1), IMAGE_ICON,
                                                   GetSystemMetrics(SM_CXSMICON), GetSystemMetrics(SM_CYSMICON),
                                                   LR_DEFAULTCOLOR));
        if (data.hIcon == nullptr)
        {
            data.hIcon = LoadIconW(nullptr, IDI_APPLICATION);
        }
        {
            std::scoped_lock lock{text_mutex};
            copy_text(data.szTip, status_text);
        }
        tray_added = Shell_NotifyIconW(NIM_ADD, &data) != 0;
        if (tray_added)
        {
            data.uVersion = NOTIFYICON_VERSION_4;
            Shell_NotifyIconW(NIM_SETVERSION, &data);
        }
    }

    void video_window::state::update_tray_icon()
    {
        if (!tray_added)
        {
            return;
        }
        NOTIFYICONDATAW data{};
        data.cbSize = sizeof(data);
        data.hWnd = window;
        data.uID = tray_icon_id;
        data.uFlags = NIF_TIP | NIF_SHOWTIP;
        {
            std::scoped_lock lock{text_mutex};
            copy_text(data.szTip, status_text);
        }
        Shell_NotifyIconW(NIM_MODIFY, &data);
    }

    void video_window::state::remove_tray_icon()
    {
        if (!tray_added)
        {
            return;
        }
        NOTIFYICONDATAW data{};
        data.cbSize = sizeof(data);
        data.hWnd = window;
        data.uID = tray_icon_id;
        Shell_NotifyIconW(NIM_DELETE, &data);
        tray_added = false;
    }

    void video_window::state::show_tray_menu()
    {
        HMENU const menu = CreatePopupMenu();
        if (menu == nullptr)
        {
            return;
        }
        std::wstring status;
        std::wstring usb_line;
        {
            std::scoped_lock lock{text_mutex};
            status = status_text;
            usb_line = usb_link_text;
        }
        auto const item = [menu](UINT identifier, ui_text label, std::wstring_view key = {}, bool checked = false,
                                 bool enabled = true)
        {
            std::wstring text{ui_string(label)};
            if (!key.empty())
            {
                text += L'\t';
                text += key;
            }
            AppendMenuW(menu, MF_STRING | (checked ? MF_CHECKED : 0U) | (enabled ? 0U : MF_GRAYED), identifier,
                        text.c_str());
        };
        AppendMenuW(menu, MF_STRING | MF_GRAYED, 0, status.c_str());
        AppendMenuW(menu, MF_STRING | MF_GRAYED, 0, usb_line.c_str());
        if (enable_adapter_offer.load())
        {
            item(menu_enable_adapter, ui_text::enable_usb_adapter_menu);
        }
        if (data_guard_offer.load())
        {
            item(menu_data_guard, ui_text::protect_mobile_data_menu);
        }
        AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
        // switching here never touches the USB device: the cable keeps charging
        item(menu_prefer_usb, ui_text::prefer_usb_link);
        item(menu_wifi_only, ui_text::wifi_only);
        CheckMenuRadioItem(menu, menu_prefer_usb, menu_wifi_only,
                           prefer_usb_link.load() ? menu_prefer_usb : menu_wifi_only, MF_BYCOMMAND);
        AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
        item(menu_mode_quality, ui_text::mode_quality);
        item(menu_mode_balanced, ui_text::mode_balanced);
        item(menu_mode_performance, ui_text::mode_performance);
        performance_mode const current_mode = mode.load();
        CheckMenuRadioItem(menu, menu_mode_quality, menu_mode_performance,
                           current_mode == performance_mode::quality       ? menu_mode_quality
                           : current_mode == performance_mode::performance ? menu_mode_performance
                                                                           : menu_mode_balanced,
                           MF_BYCOMMAND);
        AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
        bool const shown = has_video && is_visible.load();
        item(menu_crop_off, ui_text::crop_off);
        item(menu_crop_automatic, ui_text::crop_automatic, L"C");
        item(menu_crop_select, ui_text::crop_select, L"X", false, shown);
        crop_mode const current_crop = crop.load();
        CheckMenuRadioItem(menu, menu_crop_off, menu_crop_select,
                           current_crop == crop_mode::automatic ? menu_crop_automatic
                           : current_crop == crop_mode::manual  ? menu_crop_select
                                                                : menu_crop_off,
                           MF_BYCOMMAND);
        AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
        item(menu_remote_control, ui_text::control_phone, L"F8", control_wanted.load());
        item(menu_clipboard_sync, ui_text::clipboard_sync, {}, clipboard_sync.load());
        AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
        item(menu_fullscreen, is_fullscreen.load() ? ui_text::exit_full_screen : ui_text::full_screen, L"F11", false,
             shown);
        item(menu_always_on_top, ui_text::always_on_top, L"T", always_on_top.load());
        item(menu_mute, ui_text::mute, L"M", muted.load());
        item(menu_screenshot, ui_text::screenshot, L"F9", false, shown);
        AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
        item(menu_autostart, ui_text::start_with_windows, {}, autostart.load());
        item(menu_open_log, ui_text::open_log, {}, false, log_available.load());
        item(menu_about, ui_text::about);
        AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
        item(menu_exit, ui_text::exit);
        POINT cursor{};
        GetCursorPos(&cursor);
        SetForegroundWindow(window); // required so the menu closes on outside clicks
        auto const chosen = static_cast<UINT>(TrackPopupMenuEx(menu, TPM_RETURNCMD | TPM_RIGHTBUTTON | TPM_NONOTIFY,
                                                               cursor.x, cursor.y, window, nullptr));
        DestroyMenu(menu);
        PostMessageW(window, WM_NULL, 0, 0);
        switch (chosen)
        {
        case menu_fullscreen:
            tray(tray_command::toggle_fullscreen);
            break;
        case menu_always_on_top:
            tray(tray_command::toggle_always_on_top);
            break;
        case menu_data_guard:
            tray(tray_command::apply_data_guard);
            break;
        case menu_enable_adapter:
            tray(tray_command::enable_link_adapter);
            break;
        case menu_prefer_usb:
            tray(tray_command::prefer_usb_link);
            break;
        case menu_wifi_only:
            tray(tray_command::wifi_only);
            break;
        case menu_mute:
            tray(tray_command::toggle_mute);
            break;
        case menu_mode_quality:
            tray(tray_command::mode_quality);
            break;
        case menu_mode_balanced:
            tray(tray_command::mode_balanced);
            break;
        case menu_mode_performance:
            tray(tray_command::mode_performance);
            break;
        case menu_mode_latency:
            tray(tray_command::mode_latency);
            break;
        case menu_crop_off:
            tray(tray_command::crop_off);
            break;
        case menu_crop_automatic:
            tray(tray_command::crop_automatic);
            break;
        case menu_crop_select:
            tray(tray_command::crop_select);
            break;
        case menu_remote_control:
            tray(tray_command::toggle_remote_control);
            break;
        case menu_clipboard_sync:
            tray(tray_command::toggle_clipboard_sync);
            break;
        case menu_screenshot:
            tray(tray_command::save_screenshot);
            break;
        case menu_autostart:
            tray(tray_command::toggle_autostart);
            break;
        case menu_open_log:
            tray(tray_command::open_log);
            break;
        case menu_check_for_updates:
            tray(tray_command::check_for_updates);
            break;
        case menu_about:
            tray(tray_command::about);
            break;
        case menu_exit:
            tray(tray_command::exit);
            break;
        default:
            break;
        }
    }

    void video_window::state::tray(tray_command command)
    {
        if (command == tray_command::toggle_fullscreen)
        {
            if (has_video && is_visible.load())
            {
                if (IsIconic(window))
                {
                    ShowWindow(window, SW_RESTORE);
                }
                bring_to_front(window);
                apply_always_on_top();
                set_fullscreen(!is_fullscreen.load());
            }
            return;
        }
        if (command == tray_command::toggle_always_on_top)
        {
            end_framing(); // another choice was made
            bool const enabled = !always_on_top.load();
            always_on_top.store(enabled);
            store_number(setting_always_on_top, enabled ? 1U : 0U);
            apply_always_on_top();
            return;
        }
        if (command == tray_command::crop_select)
        {
            begin_framing();
            return;
        }
        end_framing(); // another choice was made
        if (!detached && callbacks.on_tray_command)
        {
            callbacks.on_tray_command(command);
        }
    }

    void video_window::state::refresh_standby()
    {
        if (!standby)
        {
            return;
        }
        standby_model model;
        model.title = std::wstring{ui_string(ui_text::waiting_for_connection)};
        std::wstring_view const name_view = receiver_name;
        model.subtitle = ui_format(ui_text::select_on_iphone, std::span<std::wstring_view const>{&name_view, 1});
        model.action_label = std::wstring{ui_string(ui_text::settings)};
        model.corner_ratio = is_fullscreen.load() ? 0.0 : corner_ratio();
        model.button_hovered = standby_button_hovered;
        model.button_pressed = standby_button_pressed;
        standby->set_model(std::move(model));
    }

    void video_window::state::show_waiting_window()
    {
        if (has_video)
        {
            if (IsIconic(window) != FALSE)
            {
                ShowWindow(window, SW_RESTORE);
            }
            bring_to_front(window);
            apply_always_on_top();
            return;
        }
        if (video_width <= 0 || video_height <= 0 || video_width > video_height)
        {
            video_width = standby_video_width;
            video_height = standby_video_height;
        }
        if (!is_visible.load())
        {
            if (IsZoomed(window) != FALSE || IsIconic(window) != FALSE)
            {
                placement_pending = true;
            }
            else if (!is_fullscreen.load())
            {
                place_for_video(shown_once);
            }
            internal_show = true;
            ShowWindow(window, SW_SHOWNORMAL);
            internal_show = false;
            bring_to_front(window);
            apply_always_on_top();
            is_visible.store(true);
            shown_once = true;
        }
        else
        {
            if (IsIconic(window) != FALSE)
            {
                ShowWindow(window, SW_RESTORE);
            }
            bring_to_front(window);
            apply_always_on_top();
        }
        stream_active.store(false);
        apply_keep_awake();
        refresh_standby();
        if (standby)
        {
            standby->show();
        }
        refresh_overlay();
        owner_changed_overlays();
        update_dim();
    }

    void video_window::state::refresh_overlay()
    {
        if (!overlay)
        {
            return;
        }
        overlay_model model;
        {
            std::scoped_lock lock{text_mutex};
            model.transport = stream_transport;
            model.detail = stream_detail;
        }
        model.prefer_usb_link = prefer_usb_link.load();
        model.fullscreen = is_fullscreen.load();
        model.muted = muted.load();
        model.offer_data_guard = data_guard_offer.load();
        model.offer_enable_adapter = enable_adapter_offer.load();
        model.phone_mode = controlling();
        // the top bar belongs to the windowed picture
        model.chrome_visible = is_visible.load() && !is_fullscreen.load() && !framing;
        model.corner_ratio = is_fullscreen.load() ? 0.0 : corner_ratio();
        overlay->set_model(model);
        if (top_bar)
        {
            top_bar->set_model(std::move(model));
        }
    }

    void video_window::state::on_overlay_command(overlay_command command)
    {
        switch (command)
        {
        case overlay_command::toggle_fullscreen:
            set_fullscreen(!is_fullscreen.load());
            break;
        case overlay_command::prefer_usb_link:
            tray(tray_command::prefer_usb_link);
            break;
        case overlay_command::wifi_only:
            tray(tray_command::wifi_only);
            break;
        case overlay_command::toggle_mute:
            tray(tray_command::toggle_mute);
            break;
        case overlay_command::apply_data_guard:
            // the click is user input to this process: it may take the
            // foreground, so the UAC prompt opens instead of flashing
            SetForegroundWindow(window);
            tray(tray_command::apply_data_guard);
            break;
        case overlay_command::enable_link_adapter:
            SetForegroundWindow(window);
            tray(tray_command::enable_link_adapter);
            break;
        case overlay_command::save_screenshot:
            tray(tray_command::save_screenshot);
            break;
        case overlay_command::open_menu:
            show_tray_menu();
            break;
        case overlay_command::phone_home:
            if (!detached && callbacks.on_home_button)
            {
                callbacks.on_home_button();
            }
            break;
        case overlay_command::app_switcher:
            if (!detached && callbacks.on_app_switcher)
            {
                callbacks.on_app_switcher();
            }
            break;
        case overlay_command::minimize_window:
            ShowWindow(window, SW_MINIMIZE);
            break;
        case overlay_command::close_window:
            if (!detached && callbacks.on_close_requested)
            {
                callbacks.on_close_requested();
            }
            break;
        }
    }

    LRESULT video_window::state::handle(UINT message, WPARAM wparam, LPARAM lparam)
    {
        if (taskbar_created_message != 0 && message == taskbar_created_message)
        {
            // Explorer restarted: the notification area lost our icon
            tray_added = false;
            add_tray_icon();
            return 0;
        }
        if (second_launch_message != 0 && message == second_launch_message)
        {
            if (static_cast<std::uintptr_t>(wparam) != instance_tag)
            {
                return 0; // addressed to a receiver with another name
            }
            if (is_visible.load())
            {
                if (IsIconic(window))
                {
                    ShowWindow(window, SW_RESTORE);
                }
                bring_to_front(window);
                apply_always_on_top();
                if (!detached && callbacks.on_second_launch)
                {
                    callbacks.on_second_launch();
                }
            }
            else
            {
                // Reopen the waiting window when the user starts MirrorDock again
                // while it was hidden in the notification area.
                show_waiting_window();
            }
            return second_launch_answer;
        }
        switch (message)
        {
        case message_show:
        {
            bool const was_waiting = !std::exchange(has_video, true);
            standby_button_hovered = false;
            standby_button_pressed = false;
            if (standby)
            {
                standby->hide();
            }
            bool const aspect_changed =
                static_cast<int>(wparam) != video_width || static_cast<int>(lparam) != video_height;
            video_width = static_cast<int>(wparam);
            video_height = static_cast<int>(lparam);
            if (aspect_changed)
            {
                end_framing(); // the picture being framed is gone
            }
            if (!is_visible.load())
            {
                if (IsZoomed(window) || IsIconic(window))
                {
                    // hidden while maximized or minimized: SW_SHOWNORMAL below
                    // restores the old rectangle (the previous stream's shape),
                    // and WM_SIZE(SIZE_RESTORED) then shapes it for this one
                    placement_pending = true;
                }
                else if (!is_fullscreen.load())
                {
                    place_for_video(shown_once);
                }
                internal_show = true;
                ShowWindow(window, SW_SHOWNORMAL);
                internal_show = false;
                bring_to_front(window);
                apply_always_on_top();
                is_visible.store(true);
                // keep the monitor awake while mirrored video is on screen
                stream_active.store(true);
                apply_keep_awake();
                update_dim();
                if (fullscreen_wanted)
                {
                    enter_fullscreen();
                }
                shown_once = true;
                // like a player: show the controls briefly when playback starts
                refresh_overlay();
                owner_changed_overlays();
                if (overlay && is_fullscreen.load())
                {
                    overlay->activity();
                }
            }
            else
            {
                if (was_waiting)
                {
                    if (IsIconic(window) != FALSE)
                    {
                        ShowWindow(window, SW_RESTORE);
                    }
                    stream_active.store(true);
                    apply_keep_awake();
                    if (aspect_changed)
                    {
                        if (is_fullscreen.load() || IsZoomed(window) || IsIconic(window))
                        {
                            placement_pending = true;
                        }
                        else
                        {
                            place_for_video(true);
                        }
                    }
                    if (fullscreen_wanted)
                    {
                        enter_fullscreen();
                    }
                    refresh_overlay();
                    owner_changed_overlays();
                    update_dim();
                    if (overlay && is_fullscreen.load())
                    {
                        overlay->activity();
                    }
                }
                else if (aspect_changed)
                {
                    if (is_fullscreen.load() || IsZoomed(window) || IsIconic(window))
                    {
                        // re-shape when the window is back to its normal state
                        placement_pending = true;
                    }
                    else
                    {
                        place_for_video(true);
                    }
                }
            }
            return 0;
        }
        case message_show_waiting:
            show_waiting_window();
            return 0;
        case message_video_stopped:
            end_framing();
            release_remote_input();
            has_video = false;
            stream_active.store(false);
            apply_keep_awake();
            if (overlay)
            {
                overlay->hide();
            }
            if (is_visible.load())
            {
                leave_fullscreen();
                video_width = standby_video_width;
                video_height = standby_video_height;
                if (IsZoomed(window) == FALSE && IsIconic(window) == FALSE)
                {
                    place_for_video(true);
                }
                refresh_standby();
                if (standby)
                {
                    standby->show();
                }
                refresh_overlay();
                owner_changed_overlays();
                update_dim();
            }
            return 0;
        case message_hide:
            end_framing();
            release_remote_input();
            has_video = false;
            stream_active.store(false);
            standby_button_hovered = false;
            standby_button_pressed = false;
            if (standby)
            {
                standby->hide();
            }
            if (top_bar)
            {
                top_bar->hide();
            }
            if (overlay)
            {
                overlay->hide();
            }
            if (is_visible.load())
            {
                // fullscreen_wanted is kept: the next session opens the same way
                leave_fullscreen();
                ShowWindow(window, SW_HIDE);
                is_visible.store(false);
                refresh_overlay(); // the title bar and the bottom bar go with the window
                apply_keep_awake();
                update_dim();
            }
            return 0;
        case WM_SHOWWINDOW:
            if (wparam != FALSE && !internal_show && !is_visible.load() && !has_video)
            {
                // An external dock or shell showed the window before any phone
                // connected: turn it into the proper waiting-for-connection card.
                PostMessageW(window, message_show_waiting, 0, 0);
            }
            break;
        case message_keep_awake:
            apply_keep_awake();
            return 0;
        case message_detach:
            // The function objects stay alive: one of them may be running
            // further up this very stack (a callback inside a modal loop, such
            // as a message box, still receives sent messages).
            end_framing();
            release_remote_input();
            detached = true;
            return 0;
        case message_remote_control:
            apply_remote_control();
            return 0;
        case WM_ACTIVATE:
            window_active = LOWORD(wparam) != WA_INACTIVE;
            update_dim();
            break;
        case WM_KILLFOCUS:
            // another window gets the keys: none stays down on the phone
            release_remote_input();
            escape_taken = false; // its release goes elsewhere
            window_active = false;
            update_dim();
            break;
        case WM_NCCALCSIZE:
            // the picture fills the whole window: no frame is taken out of it
            if (wparam != FALSE && !IsZoomed(window))
            {
                return 0;
            }
            break;
        case WM_NCHITTEST:
        {
            if (is_fullscreen.load() || framing)
            {
                break;
            }
            // Resizing is handled strictly on the outer frosted-glass frame
            // (top_bar), never on the phone screen itself.  For the four
            // transparent corner triangles outside the phone's rounded display
            // curve, let hits pass straight through to the visible frosted
            // shell behind this window so all four frosted corners resize
            // cleanly while the entire phone screen stays HTCLIENT.
            if (IsZoomed(window) == FALSE && top_bar && top_bar->is_visible())
            {
                POINT cursor{GET_X_LPARAM(lparam), GET_Y_LPARAM(lparam)};
                ScreenToClient(window, &cursor);
                RECT client{};
                GetClientRect(window, &client);
                double const radius = std::min(client.right, client.bottom) * corner_ratio();
                if (radius > 1.0)
                {
                    double const half_w = client.right * 0.5;
                    double const half_h = client.bottom * 0.5;
                    double const dx = std::max(std::abs(cursor.x + 0.5 - half_w) - (half_w - radius), 0.0);
                    double const dy = std::max(std::abs(cursor.y + 0.5 - half_h) - (half_h - radius), 0.0);
                    if (dx * dx + dy * dy > radius * radius)
                    {
                        return HTTRANSPARENT;
                    }
                }
            }
            return HTCLIENT;
        }
        case message_title:
        {
            std::wstring title;
            {
                std::scoped_lock lock{text_mutex};
                title = pending_title;
            }
            if (!framing) // the title shows the framing hint; end_framing sets this one
            {
                SetWindowTextW(window, title.c_str());
            }
            refresh_overlay();
            return 0;
        }
        case message_toggle_fullscreen:
            set_fullscreen(!is_fullscreen.load());
            return 0;
        case message_tray_update:
            update_tray_icon();
            refresh_overlay(); // the title bar shows the status line
            return 0;
        case message_overlay_update:
            refresh_overlay();
            return 0;
        case message_device_model:
            // the model decides the screen's corner shape: the picture, the
            // hover border and the darkening layer take it now
            report_client_size();
            refresh_overlay();
            update_dim();
            return 0;
        case message_notice:
            if (overlay)
            {
                std::wstring text;
                {
                    std::scoped_lock lock{text_mutex};
                    text = notice_text;
                }
                overlay->notice(std::move(text));
            }
            return 0;
        case message_tray_notify:
            if (tray_added)
            {
                NOTIFYICONDATAW data{};
                data.cbSize = sizeof(data);
                data.hWnd = window;
                data.uID = tray_icon_id;
                data.uFlags = NIF_INFO;
                data.dwInfoFlags = NIIF_INFO;
                {
                    std::scoped_lock lock{text_mutex};
                    copy_text(data.szInfoTitle, notify_title);
                    copy_text(data.szInfo, notify_text);
                    balloon_action = notify_action;
                }
                Shell_NotifyIconW(NIM_MODIFY, &data);
            }
            return 0;
        case message_tray_callback:
            switch (LOWORD(lparam))
            {
            case WM_CONTEXTMENU:
            case WM_RBUTTONUP:
                show_tray_menu();
                return 0;
            case NIN_SELECT:
            case NIN_KEYSELECT:
            case WM_LBUTTONDBLCLK:
                if (is_visible.load())
                {
                    if (IsIconic(window))
                    {
                        ShowWindow(window, SW_RESTORE);
                    }
                    bring_to_front(window);
                    apply_always_on_top();
                }
                else
                {
                    // Open the waiting-for-connection window (right-click opens the menu)
                    show_waiting_window();
                }
                return 0;
            case NIN_BALLOONUSERCLICK:
                // the click gives this process the foreground, so a UAC
                // prompt started now opens directly instead of flashing
                if (std::optional<tray_command> const action = std::exchange(balloon_action, std::nullopt); action)
                {
                    SetForegroundWindow(window);
                    tray(*action);
                }
                return 0;
            case NIN_BALLOONTIMEOUT:
            case NIN_BALLOONHIDE:
                balloon_action.reset();
                return 0;
            default:
                return 0;
            }
        case message_quit:
            KillTimer(window, cursor_timer_id);
            if (clipboard_listener_added)
            {
                RemoveClipboardFormatListener(window);
                clipboard_listener_added = false;
            }
            if (drop != nullptr)
            {
                RevokeDragDrop(window);
                drop->Release();
                drop = nullptr;
            }
            destroy_dim();
            standby.reset();
            overlay.reset(); // owned popup: destroy before the owner
            top_bar.reset();
            remove_tray_icon();
            if (device_notification != nullptr)
            {
                UnregisterDeviceNotification(device_notification);
                device_notification = nullptr;
            }
            SetThreadExecutionState(ES_CONTINUOUS);
            DestroyWindow(window);
            if (ole_initialized)
            {
                OleUninitialize();
                ole_initialized = false;
            }
            return 0;
        case WM_QUERYENDSESSION:
            return TRUE;
        case WM_ENDSESSION:
            if (wparam != FALSE && !detached && callbacks.on_session_ending)
            {
                callbacks.on_session_ending();
            }
            return 0;
        case WM_DESTROY:
            PostQuitMessage(0);
            return 0;
        case WM_CLOSE:
            // the window is reused for the next session: hide, never destroy
            if (!detached && callbacks.on_close_requested)
            {
                callbacks.on_close_requested();
            }
            return 0;
        case WM_SIZE:
            if (wparam != SIZE_MINIMIZED)
            {
                report_client_size();
            }
            if (overlay)
            {
                overlay->owner_changed();
            }
            if (top_bar)
            {
                top_bar->owner_changed();
            }
            if (standby)
            {
                standby->owner_changed();
            }
            update_dim();
            if (wparam == SIZE_RESTORED && placement_pending && !placing && !is_fullscreen.load())
            {
                // the phone rotated while the window was maximized or minimized
                place_for_video(true);
            }
            return 0;
        case WM_SIZING:
            if (!is_fullscreen.load())
            {
                constrain_to_video_aspect(wparam, *reinterpret_cast<RECT *>(lparam));
                resized_by_user = true;
                return TRUE;
            }
            break;
        case WM_ENTERSIZEMOVE:
            // Keep the dimming layer hidden during the modal move/size loop,
            // while keeping the hover frosted shell visible and tracking live.
            size_move_loop = true;
            if (dim_window != nullptr && IsWindowVisible(dim_window) != FALSE)
            {
                ShowWindow(dim_window, SW_HIDE);
            }
            if (top_bar)
            {
                top_bar->set_dragging(true);
            }
            return 0;
        case WM_EXITSIZEMOVE:
            size_move_loop = false;
            if (top_bar)
            {
                top_bar->set_dragging(false);
            }
            remember_placement(std::exchange(resized_by_user, false));
            owner_changed_overlays();
            update_dim();
            if (top_bar && IsWindowVisible(window) != FALSE && IsIconic(window) == FALSE)
            {
                if (cursor_on_top_bar())
                {
                    top_bar->activity();
                }
                else
                {
                    top_bar->pointer_left();
                }
            }
            return 0;
        case WM_WINDOWPOSCHANGED:
        {
            auto const *pos = reinterpret_cast<WINDOWPOS const *>(lparam);
            constexpr UINT unchanged = SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER;
            if (top_bar && (pos->flags & unchanged) != unchanged)
            {
                // Keep the unowned frosted shell glued directly behind this
                // window across moves, resizes and Z-order changes (including
                // live dragging).
                top_bar->owner_changed();
            }
            if (standby && (pos->flags & (SWP_NOMOVE | SWP_NOSIZE)) != (SWP_NOMOVE | SWP_NOSIZE))
            {
                standby->owner_changed();
            }
            break;
        }
        case WM_MOVE:
            if (overlay && !size_move_loop)
            {
                overlay->owner_changed();
            }
            if (top_bar)
            {
                top_bar->owner_changed();
            }
            if (standby)
            {
                standby->owner_changed();
            }
            update_dim();
            return 0;
        case WM_ERASEBKGND:
            return 1;
        case WM_PAINT:
        {
            PAINTSTRUCT paint{};
            BeginPaint(window, &paint);
            EndPaint(window, &paint);
            return 0;
        }
        case WM_LBUTTONDBLCLK:
            // A double-click switches full screen on and off while the window
            // shows video and is not controlling the phone.
            if (has_video && !framing && !controlling())
            {
                log::debug("window: double-click, full screen {}", is_fullscreen.load() ? "off" : "on");
                set_fullscreen(!is_fullscreen.load());
                return 0;
            }
            [[fallthrough]];
        case WM_LBUTTONDOWN:
            if (!has_video && is_visible.load() && standby &&
                standby->hit_button(GET_X_LPARAM(lparam), GET_Y_LPARAM(lparam)))
            {
                standby_button_pressed = true;
                SetCapture(window);
                refresh_standby();
                return 0;
            }
            if (framing)
            {
                RECT const picture = picture_rectangle();
                frame_anchor = POINT{std::clamp(static_cast<LONG>(GET_X_LPARAM(lparam)), picture.left, picture.right),
                                     std::clamp(static_cast<LONG>(GET_Y_LPARAM(lparam)), picture.top, picture.bottom)};
                frame_corner = frame_anchor;
                framing_drag = true;
                SetCapture(window);
                return 0;
            }
            // The window has no title bar: without control a drag anywhere on
            // the picture moves it (a double-click still toggles full screen);
            // while controlling, Alt + drag does (a plain press is a finger).
            if (!is_fullscreen.load() && !IsZoomed(window) &&
                (!controlling() || GetKeyState(VK_MENU) < 0))
            {
                if (!held_keys.empty())
                {
                    held_keys.clear(); // Alt must not stay down on the phone
                    if (!detached && callbacks.on_keys)
                    {
                        callbacks.on_keys(held_keys);
                    }
                }
                POINT cursor{};
                GetCursorPos(&cursor);
                ReleaseCapture();
                SendMessageW(window, WM_NCLBUTTONDOWN, HTCAPTION, MAKELPARAM(cursor.x, cursor.y));
                return 0;
            }
            if (controlling())
            {
                // a finger goes down where the pointer is; on the picture's
                // bottom band a press is the phone's swipe up from the bottom;
                // below the picture (the bottom bar, whose buttons may not be
                // showing) a press drags the window
                POINT const point{GET_X_LPARAM(lparam), GET_Y_LPARAM(lparam)};
                if (auto const position = picture_fraction(point, false); position)
                {
                    RECT const picture = picture_rectangle();
                    int const band =
                        std::max(static_cast<int>((picture.bottom - picture.top) * bottom_swipe_band),
                                 MulDiv(bottom_swipe_band_least_dip, static_cast<int>(GetDpiForWindow(window)), 96));
                    if (point.y >= picture.bottom - band && position->first >= 0.25 && position->first <= 0.75)
                    {
                        begin_bottom_swipe(point);
                        return 0;
                    }
                    int const left_band =
                        std::max(static_cast<int>((picture.right - picture.left) * left_swipe_band),
                                 MulDiv(left_swipe_band_least_dip, static_cast<int>(GetDpiForWindow(window)), 96));
                    if (point.x <= picture.left + left_band && position->second <= 0.88)
                    {
                        begin_left_swipe(point);
                        return 0;
                    }
                    pointer_pressed = true;
                    pointer_position = *position;
                    pointer_moved_at = std::chrono::steady_clock::now();
                    if (top_bar)
                    {
                        top_bar->dismiss(); // a finger on the picture: no bar
                    }
                    SetCapture(window);
                    SetTimer(window, pointer_hold_timer_id, pointer_hold_interval_ms, nullptr);
                    if (!detached && callbacks.on_pointer)
                    {
                        callbacks.on_pointer(pointer_action::press, pointer_position.first, pointer_position.second);
                    }
                }
                else if (!is_fullscreen.load() && !IsZoomed(window))
                {
                    POINT cursor{};
                    GetCursorPos(&cursor);
                    ReleaseCapture();
                    SendMessageW(window, WM_NCLBUTTONDOWN, HTCAPTION, MAKELPARAM(cursor.x, cursor.y));
                }
                return 0;
            }
            break;
        case WM_LBUTTONUP:
            if (std::exchange(standby_button_pressed, false))
            {
                if (GetCapture() == window)
                {
                    ReleaseCapture();
                }
                bool const clicked =
                    !has_video && standby && standby->hit_button(GET_X_LPARAM(lparam), GET_Y_LPARAM(lparam));
                refresh_standby();
                if (clicked)
                {
                    show_tray_menu();
                }
                return 0;
            }
            if (framing && framing_drag)
            {
                finish_framing();
                return 0;
            }
            if (swiping)
            {
                end_bottom_swipe(POINT{GET_X_LPARAM(lparam), GET_Y_LPARAM(lparam)});
                return 0;
            }
            if (left_swiping)
            {
                end_left_swipe(POINT{GET_X_LPARAM(lparam), GET_Y_LPARAM(lparam)});
                return 0;
            }
            if (pointer_pressed)
            {
                if (auto const position = pointer_fraction(POINT{GET_X_LPARAM(lparam), GET_Y_LPARAM(lparam)});
                    position)
                {
                    pointer_position = {position->first, std::clamp(position->second, 0.0, 1.0)};
                }
                release_remote_input();
                return 0;
            }
            break;
        case WM_MOUSEWHEEL:
        case WM_MOUSEHWHEEL:
            if (controlling())
            {
                // (the position of this message is in screen coordinates)
                POINT pointer{GET_X_LPARAM(lparam), GET_Y_LPARAM(lparam)};
                ScreenToClient(window, &pointer);
                if (auto const position = picture_fraction(pointer, false);
                    position && !pointer_pressed && !left_swiping && !detached && callbacks.on_wheel)
                {
                    int const raw = GET_WHEEL_DELTA_WPARAM(wparam);
                    double const notches = static_cast<double>(raw) / WHEEL_DELTA;
                    bool const fine = raw != 0 && (raw % WHEEL_DELTA) != 0;
                    // a tilting wheel, or Shift with the wheel, scrolls sideways
                    bool const sideways =
                        message == WM_MOUSEHWHEEL || (GET_KEYSTATE_WPARAM(wparam) & MK_SHIFT) != 0;
                    callbacks.on_wheel(position->first, position->second,
                                       sideways ? (message == WM_MOUSEHWHEEL ? notches : -notches) : 0.0,
                                       sideways ? 0.0 : notches, fine);
                }
                return 0;
            }
            break;
        case WM_MBUTTONDOWN:
            if (controlling())
            {
                if (!detached && callbacks.on_home_button)
                {
                    callbacks.on_home_button();
                }
                return 0;
            }
            break;
        case WM_RBUTTONDOWN:
            if (framing)
            {
                end_framing();
                right_click_consumed = true;
                return 0;
            }
            break;
        case WM_RBUTTONUP:
            if (std::exchange(right_click_consumed, false))
            {
                return 0; // no WM_CONTEXTMENU for the click that cancelled a frame
            }
            if (!framing)
            {
                // right click: the menu, with or without control (opened here,
                // not left to WM_CONTEXTMENU)
                show_cursor_again();
                show_tray_menu();
                return 0;
            }
            break;
        case WM_CONTEXTMENU:
            // right click anywhere on the picture (or the Menu key): the same
            // menu as the notification-area icon and the control bar's "more"
            if (!framing)
            {
                show_cursor_again();
                show_tray_menu();
                return 0;
            }
            break;
        case WM_CAPTURECHANGED:
            if (std::exchange(standby_button_pressed, false))
            {
                refresh_standby();
            }
            if (framing_drag)
            {
                // another window took the mouse: this drag is over, framing stays armed
                framing_drag = false;
                hide_frame();
            }
            if (swiping)
            {
                end_bottom_swipe(std::nullopt); // another window took the mouse: nothing is sent
            }
            if (left_swiping)
            {
                end_left_swipe(std::nullopt);
            }
            if (pointer_pressed)
            {
                release_remote_input(); // the finger lifts where it was
            }
            break;
        case WM_KEYUP:
        case WM_SYSKEYUP:
            if (wparam == VK_ESCAPE && std::exchange(escape_taken, false))
            {
                return 0; // the release of a press the window has used
            }
            if (controlling() && control_key(false, wparam, lparam))
            {
                return 0;
            }
            break;
        case WM_CHAR:
        case WM_SYSDEADCHAR:
        case WM_DEADCHAR:
            if (controlling())
            {
                return 0;
            }
            break;
        case WM_KEYDOWN:
            if (wparam == VK_ESCAPE && escape_taken)
            {
                return 0; // the auto-repeat of a press the window has used
            }
            if (framing)
            {
                // only Esc while a frame is being drawn
                if (wparam == VK_ESCAPE)
                {
                    end_framing();
                    escape_taken = true;
                }
                return 0;
            }
            // Esc leaves full screen before anything else looks at the key:
            // while the phone is controlled it is the window's key too, and
            // the phone gets neither this press, nor its auto-repeat, nor its
            // release (escape_taken).
            if (wparam == VK_ESCAPE && is_fullscreen.load())
            {
                log::debug("window: Esc, full screen off");
                set_fullscreen(false);
                escape_taken = true;
                return 0;
            }
            if (wparam == VK_F2 && controlling())
            {
                if ((lparam & (1 << 30)) == 0)
                {
                    open_quick_input();
                }
                return 0;
            }
            if (wparam == VK_F8)
            {
                if ((lparam & (1 << 30)) == 0) // not the auto-repeat of a held key
                {
                    tray(tray_command::toggle_remote_control);
                }
                return 0;
            }
            // the screenshot is the window's key too: it works the same
            // whether the phone is controlled or not
            if (wparam == VK_F9)
            {
                if ((lparam & (1 << 30)) == 0)
                {
                    tray(tray_command::save_screenshot);
                }
                return 0;
            }
            if (controlling() && control_key(true, wparam, lparam))
            {
                return 0;
            }
            if ((GetKeyState(VK_CONTROL) < 0) &&
                (wparam == VK_OEM_PLUS || wparam == VK_ADD || wparam == VK_OEM_MINUS || wparam == VK_SUBTRACT ||
                 wparam == '0' || wparam == VK_NUMPAD0))
            {
                if ((lparam & (1 << 30)) == 0)
                {
                    int const dir = (wparam == VK_OEM_PLUS || wparam == VK_ADD)       ? 1
                                    : (wparam == VK_OEM_MINUS || wparam == VK_SUBTRACT) ? -1
                                                                                        : 0;
                    step_window_size(dir);
                }
                return 0;
            }
            if (wparam == 'C')
            {
                tray(crop.load() == crop_mode::automatic ? tray_command::crop_off : tray_command::crop_automatic);
                return 0;
            }
            if (wparam == 'X')
            {
                if (has_video)
                {
                    tray(tray_command::crop_select);
                }
                return 0;
            }
            if (wparam == 'F' || wparam == VK_F11)
            {
                if (has_video)
                {
                    set_fullscreen(!is_fullscreen.load());
                }
                return 0;
            }
            if (wparam == 'T')
            {
                tray(tray_command::toggle_always_on_top);
                return 0;
            }
            if (wparam == 'M')
            {
                tray(tray_command::toggle_mute);
                return 0;
            }
            if (wparam == VK_ESCAPE)
            {
                set_fullscreen(false);
                return 0;
            }
            break;
        case WM_SYSKEYDOWN:
            if (wparam == VK_RETURN && (lparam & (1 << 29)) != 0)
            {
                if (has_video)
                {
                    set_fullscreen(!is_fullscreen.load());
                }
                return 0;
            }
            if (controlling() && control_key(true, wparam, lparam))
            {
                return 0; // Alt and Alt+key go to the phone (no window menu)
            }
            break;
        case WM_SYSCHAR:
            if (wparam == VK_RETURN || (controlling() && wparam != VK_SPACE))
            {
                return 0; // swallow the beep of Alt+Enter and of Alt+key sent to the phone
            }
            break;
        case WM_MOUSEMOVE:
        {
            if (framing)
            {
                if (framing_drag)
                {
                    RECT const picture = picture_rectangle();
                    frame_corner =
                        POINT{std::clamp(static_cast<LONG>(GET_X_LPARAM(lparam)), picture.left, picture.right),
                              std::clamp(static_cast<LONG>(GET_Y_LPARAM(lparam)), picture.top, picture.bottom)};
                    update_frame();
                }
                return 0;
            }
            if (swiping)
            {
                move_bottom_swipe(POINT{GET_X_LPARAM(lparam), GET_Y_LPARAM(lparam)});
            }
            if (left_swiping)
            {
                move_left_swipe(POINT{GET_X_LPARAM(lparam), GET_Y_LPARAM(lparam)});
            }
            if (pointer_pressed && !swiping && !left_swiping)
            {
                // the finger follows the pointer; it stays on the screen's
                // edge when the pointer leaves it
                if (auto const position = pointer_fraction(POINT{GET_X_LPARAM(lparam), GET_Y_LPARAM(lparam)});
                    position)
                {
                    std::pair<double, double> const adjusted{position->first, std::clamp(position->second, 0.0, 1.0)};
                    if (adjusted != pointer_position)
                    {
                        pointer_position = adjusted;
                        pointer_moved_at = std::chrono::steady_clock::now();
                        if (!detached && callbacks.on_pointer)
                        {
                            callbacks.on_pointer(pointer_action::move, pointer_position.first, pointer_position.second);
                        }
                    }
                }
            }
            // Windows also sends WM_MOUSEMOVE when the window moves under a
            // still pointer or the cursor changes: react to real movement only
            POINT pointer{};
            GetCursorPos(&pointer);
            if (pointer.x == last_pointer.x && pointer.y == last_pointer.y)
            {
                break;
            }
            last_pointer = pointer;
            if (!owner_mouse_tracked)
            {
                owner_mouse_tracked = true;
                TRACKMOUSEEVENT track{};
                track.cbSize = sizeof(track);
                track.dwFlags = TME_LEAVE;
                track.hwndTrack = window;
                TrackMouseEvent(&track);
            }
            show_cursor_again();
            // the fading bar belongs to full screen only: the windowed window
            // has its title bar and its bottom bar, the picture stays clear
            if (overlay && is_fullscreen.load())
            {
                bool show_bar = !controlling();
                if (!show_bar)
                {
                    POINT at = pointer;
                    ScreenToClient(window, &at);
                    show_bar = at.y < MulDiv(120, static_cast<int>(GetDpiForWindow(window)), 96);
                }
                if (show_bar)
                {
                    overlay->activity();
                }
            }
            if (!has_video && is_visible.load() && standby)
            {
                bool const over = standby->hit_button(GET_X_LPARAM(lparam), GET_Y_LPARAM(lparam));
                if (over != standby_button_hovered)
                {
                    standby_button_hovered = over;
                    refresh_standby();
                }
            }
            // The hover frosted-glass outer shell + top bar appears only while
            // the pointer is on the outer border, any of the four rounded corners,
            // the top title strip, or the shell itself.
            if (!is_fullscreen.load() && !framing && !pointer_pressed && !swiping && !left_swiping &&
                is_visible.load() && top_bar)
            {
                POINT const client_pt{GET_X_LPARAM(lparam), GET_Y_LPARAM(lparam)};
                if (point_on_hover_border(client_pt))
                {
                    top_bar->activity();
                }
                else
                {
                    top_bar->pointer_left();
                }
            }
            if (is_fullscreen.load())
            {
                SetTimer(window, cursor_timer_id, cursor_hide_delay_ms, nullptr);
            }
            break;
        }
        case WM_NCMOUSEMOVE:
            if (!owner_nc_mouse_tracked)
            {
                owner_nc_mouse_tracked = true;
                TRACKMOUSEEVENT track{};
                track.cbSize = sizeof(track);
                track.dwFlags = TME_LEAVE | TME_NONCLIENT;
                track.hwndTrack = window;
                TrackMouseEvent(&track);
            }
            if (!is_fullscreen.load() && !framing && !pointer_pressed && !swiping && !left_swiping &&
                is_visible.load() && top_bar)
            {
                if (wparam == HTTOP || wparam == HTTOPLEFT || wparam == HTTOPRIGHT || wparam == HTLEFT ||
                    wparam == HTRIGHT || wparam == HTBOTTOMLEFT || wparam == HTBOTTOMRIGHT || wparam == HTBOTTOM)
                {
                    top_bar->activity();
                }
                else if (!cursor_on_top_bar())
                {
                    top_bar->pointer_left();
                }
            }
            break;
        case WM_NCMOUSELEAVE:
            owner_nc_mouse_tracked = false;
            if (top_bar && !size_move_loop && !cursor_on_top_bar())
            {
                top_bar->pointer_left();
            }
            return 0;
        case WM_MOUSELEAVE:
            owner_mouse_tracked = false;
            if (std::exchange(standby_button_hovered, false))
            {
                refresh_standby();
            }
            if (top_bar && !size_move_loop && !cursor_on_top_bar())
            {
                top_bar->pointer_left();
            }
            return 0;
        case WM_TIMER:
            if (wparam == pointer_hold_timer_id)
            {
                // the finger still rests where the pointer is; not right after
                // a move, which has just said where it is (a second report of
                // the same position makes the phone see the finger stop)
                auto const &hold = swiping          ? callbacks.on_edge_pointer
                                   : left_swiping   ? callbacks.on_left_edge_pointer
                                                    : callbacks.on_pointer;
                if (pointer_pressed && !detached && hold &&
                    std::chrono::steady_clock::now() - pointer_moved_at >=
                        std::chrono::milliseconds{pointer_hold_interval_ms})
                {
                    hold(pointer_action::move, pointer_position.first, pointer_position.second);
                }
                else if (!pointer_pressed)
                {
                    KillTimer(window, pointer_hold_timer_id);
                }
                return 0;
            }
            if (wparam == cursor_timer_id)
            {
                KillTimer(window, cursor_timer_id);
                if (is_fullscreen.load() && !framing)
                {
                    cursor_hidden = true;
                    SetCursor(nullptr);
                }
                return 0;
            }
            break;
        case WM_SETCURSOR:
            if (LOWORD(lparam) == HTCLIENT)
            {
                SetCursor(framing                                ? LoadCursorW(nullptr, IDC_CROSS)
                          : cursor_hidden                        ? nullptr
                          : (!has_video && standby_button_hovered) ? LoadCursorW(nullptr, IDC_HAND)
                                                                 : LoadCursorW(nullptr, IDC_ARROW));
                return TRUE;
            }
            break;
        case WM_GETMINMAXINFO:
        {
            auto *limits = reinterpret_cast<MINMAXINFO *>(lparam);
            int const minimum_edge = MulDiv(minimum_client_edge, static_cast<int>(GetDpiForWindow(window)), 96);
            limits->ptMinTrackSize.x = minimum_edge;
            limits->ptMinTrackSize.y = minimum_edge;
            return 0;
        }
        case WM_DPICHANGED:
        {
            if (placing)
            {
                // place_for_video sizes for the new monitor itself
                return 0;
            }
            auto const *suggested = reinterpret_cast<RECT const *>(lparam);
            SetWindowPos(window, nullptr, suggested->left, suggested->top, suggested->right - suggested->left,
                         suggested->bottom - suggested->top, SWP_NOZORDER | SWP_NOACTIVATE);
            update_dim();
            return 0;
        }
        case WM_DEVICECHANGE:
            if ((wparam == DBT_DEVICEARRIVAL || wparam == DBT_DEVICEREMOVECOMPLETE) && lparam != 0 &&
                reinterpret_cast<DEV_BROADCAST_HDR const *>(lparam)->dbch_devicetype == DBT_DEVTYP_DEVICEINTERFACE &&
                !detached && callbacks.on_usb_device_change)
            {
                callbacks.on_usb_device_change();
            }
            return TRUE;
        case WM_DISPLAYCHANGE:
            // a monitor was plugged in/out or changed resolution/refresh:
            // let the engine re-detect the display and re-pace presentation
            if (is_fullscreen.load())
            {
                // keep covering the monitor at its new size
                RECT const monitor = monitor_rect(window, false);
                SetWindowPos(window, nullptr, monitor.left, monitor.top, monitor.right - monitor.left,
                             monitor.bottom - monitor.top, SWP_NOZORDER | SWP_NOACTIVATE);
            }
            if (!detached && callbacks.on_display_changed)
            {
                callbacks.on_display_changed();
            }
            return 0;
        case WM_CLIPBOARDUPDATE:
            if (!detached && callbacks.on_clipboard_changed)
            {
                callbacks.on_clipboard_changed(GetClipboardSequenceNumber());
            }
            return 0;
        default:
            break;
        }
        return DefWindowProcW(window, message, wparam, lparam);
    }

    std::uintptr_t second_launch_tag(std::wstring_view receiver_name)
    {
        // FNV-1a over the UTF-16 code units (32 bits: fits a WPARAM everywhere)
        std::uint32_t hash = 2166136261U;
        for (wchar_t const unit : receiver_name)
        {
            hash = (hash ^ static_cast<std::uint32_t>(unit)) * 16777619U;
        }
        return hash;
    }

    video_window::video_window(std::unique_ptr<state> created_state)
        : impl{std::move(created_state)}
    {
    }

    video_window::~video_window()
    {
        if (impl->window != nullptr)
        {
            PostMessageW(impl->window, message_quit, 0, 0);
        }
        if (impl->ui_thread.joinable())
        {
            impl->ui_thread.join();
        }
    }

    outcome<std::unique_ptr<video_window>> video_window::create(std::wstring title, window_callbacks callbacks,
                                                                bool start_fullscreen, bool tray_icon)
    {
        auto created = std::make_unique<state>();
        created->callbacks = std::move(callbacks);
        created->fullscreen_wanted = start_fullscreen;
        created->tray_wanted = tray_icon;
        created->receiver_name = title;
        created->status_text = title;
        created->pending_title = title;
        created->instance_tag = second_launch_tag(title);
        state *const shared = created.get();

        std::promise<status> ready;
        std::future<status> ready_result = ready.get_future();
        created->ui_thread = std::thread{[shared, title = std::move(title), &ready]
        {
            HINSTANCE const instance = GetModuleHandleW(nullptr);
            WNDCLASSEXW window_class{};
            window_class.cbSize = sizeof(window_class);
            window_class.style = CS_DBLCLKS;
            window_class.lpfnWndProc = state::procedure;
            window_class.hInstance = instance;
            window_class.hCursor = LoadCursorW(nullptr, IDC_ARROW);
            window_class.hbrBackground = static_cast<HBRUSH>(GetStockObject(BLACK_BRUSH));
            window_class.hIcon = LoadIconW(instance, MAKEINTRESOURCEW(1));
            window_class.lpszClassName = window_class_name;
            RegisterClassExW(&window_class);
            // edges of the hand-drawn crop frame: plain filled popups
            WNDCLASSEXW edge_class{};
            edge_class.cbSize = sizeof(edge_class);
            edge_class.lpfnWndProc = DefWindowProcW;
            edge_class.hInstance = instance;
            edge_class.hbrBackground = static_cast<HBRUSH>(GetStockObject(WHITE_BRUSH));
            edge_class.lpszClassName = frame_light_class_name;
            RegisterClassExW(&edge_class);
            edge_class.hbrBackground = static_cast<HBRUSH>(GetStockObject(BLACK_BRUSH));
            edge_class.lpszClassName = frame_dark_class_name;
            RegisterClassExW(&edge_class);
            // the darkening over the picture while another window has the keys
            WNDCLASSEXW dim_class{};
            dim_class.cbSize = sizeof(dim_class);
            dim_class.lpfnWndProc = DefWindowProcW;
            dim_class.hInstance = instance;
            dim_class.hbrBackground = static_cast<HBRUSH>(GetStockObject(BLACK_BRUSH));
            dim_class.lpszClassName = dim_class_name;
            RegisterClassExW(&dim_class);

            // No title bar: the window is shaped like the phone.  WS_THICKFRAME
            // keeps resizing and snapping; the frame itself is cut off again
            // in WM_NCCALCSIZE.
            constexpr DWORD window_style = WS_POPUP | WS_THICKFRAME | WS_SYSMENU | WS_MINIMIZEBOX;
            // no redirection bitmap: the picture reaches the screen through
            // DirectComposition (with alpha, for the anti-aliased corners)
            HWND const window = CreateWindowExW(WS_EX_NOREDIRECTIONBITMAP, window_class_name, title.c_str(),
                                                window_style, CW_USEDEFAULT, CW_USEDEFAULT, 960, 540, nullptr, nullptr,
                                                instance, shared);
            if (window == nullptr)
            {
                ready.set_value(std::unexpected(make_win32_failure("CreateWindowExW", GetLastError())));
                return;
            }
            shared->window = window;
            use_dark_frame(window);
            shared->dim_window = CreateWindowExW(WS_EX_LAYERED | WS_EX_TRANSPARENT | WS_EX_NOACTIVATE | WS_EX_TOOLWINDOW,
                                                 dim_class_name, L"", WS_POPUP, 0, 0, 0, 0, window, nullptr, instance,
                                                 nullptr);
            if (shared->dim_window != nullptr)
            {
                SetLayeredWindowAttributes(shared->dim_window, 0, 44, LWA_ALPHA);
                // its corners are shaped in update_dim, like the window's
                DWORD const square_corners = 1; // DWMWCP_DONOTROUND
                constexpr DWORD window_corner_preference = 33; // DWMWA_WINDOW_CORNER_PREFERENCE
                DwmSetWindowAttribute(shared->dim_window, window_corner_preference, &square_corners,
                                      sizeof(square_corners));
            }
            // file drags onto the picture (IDropTarget)
            if (SUCCEEDED(OleInitialize(nullptr)))
            {
                shared->ole_initialized = true;
            }
            if (shared->ole_initialized)
            {
                auto *target = new drop_target(
                    [shared](std::vector<std::wstring> const &paths)
                    {
                        if (!shared->detached && shared->callbacks.on_files_dropped)
                        {
                            shared->callbacks.on_files_dropped(paths);
                        }
                    },
                    [shared](bool over)
                    {
                        if (!shared->detached && shared->callbacks.on_drag_over)
                        {
                            shared->callbacks.on_drag_over(over);
                        }
                    });
                if (RegisterDragDrop(window, target) == S_OK)
                {
                    shared->drop = target;
                }
                else
                {
                    target->Release();
                    log::warning("window: dropping files is unavailable");
                }
            }
            shared->load_window_memory();
            shared->taskbar_created_message = RegisterWindowMessageW(L"TaskbarCreated");
            shared->second_launch_message = RegisterWindowMessageW(second_launch_message_name);
            if (shared->second_launch_message != 0)
            {
                // a second start is not elevated when this instance is: without
                // this, Windows would not deliver its message
                ChangeWindowMessageFilterEx(window, shared->second_launch_message, MSGFLT_ALLOW, nullptr);
            }
            shared->add_tray_icon();
            auto const on_overlay_command = [shared](overlay_command command)
            {
                shared->on_overlay_command(command);
            };
            if (auto bar = video_overlay::create(window, on_overlay_command))
            {
                shared->overlay = std::move(*bar);
            }
            else
            {
                // the window, keyboard shortcuts and tray menu still work
                log::warning("control bar unavailable: {}", bar.error().describe());
            }
            if (auto bar = video_overlay::create(window, on_overlay_command, overlay_place::top_bar))
            {
                shared->top_bar = std::move(*bar);
            }
            else
            {
                log::warning("top bar unavailable: {}", bar.error().describe());
            }
            if (auto screen = standby_overlay::create(window))
            {
                shared->standby = std::move(*screen);
            }
            else
            {
                log::warning("standby screen unavailable: {}", screen.error().describe());
            }

            DEV_BROADCAST_DEVICEINTERFACE_W filter{};
            filter.dbcc_size = sizeof(filter);
            filter.dbcc_devicetype = DBT_DEVTYP_DEVICEINTERFACE;
            shared->device_notification = RegisterDeviceNotificationW(
                window, &filter, DEVICE_NOTIFY_WINDOW_HANDLE | DEVICE_NOTIFY_ALL_INTERFACE_CLASSES);
            shared->clipboard_listener_added = AddClipboardFormatListener(window) != FALSE;
            if (!shared->clipboard_listener_added)
            {
                log::warning("window: clipboard sync listener unavailable ({})",
                             make_win32_failure("AddClipboardFormatListener", GetLastError()).describe());
            }
            ready.set_value(status{});

            MSG message{};
            while (GetMessageW(&message, nullptr, 0, 0) > 0)
            {
                TranslateMessage(&message);
                DispatchMessageW(&message);
            }
            shared->window = nullptr;
        }};

        status const started = ready_result.get();
        if (!started)
        {
            created->ui_thread.join();
            return std::unexpected(started.error());
        }
        return std::unique_ptr<video_window>{new video_window{std::move(created)}};
    }

    void *video_window::native_handle() const
    {
        return impl->window;
    }

    void video_window::detach_callbacks()
    {
        if (impl->window != nullptr)
        {
            // sent, not posted: it returns when the UI thread has done it,
            // i.e. after any callback that was running
            SendMessageW(impl->window, message_detach, 0, 0);
        }
    }

    void video_window::show_for_video(int video_width, int video_height)
    {
        PostMessageW(impl->window, message_show, static_cast<WPARAM>(video_width), static_cast<LPARAM>(video_height));
    }

    void video_window::show_waiting()
    {
        PostMessageW(impl->window, message_show_waiting, 0, 0);
    }

    void video_window::video_stopped()
    {
        PostMessageW(impl->window, message_video_stopped, 0, 0);
    }

    void video_window::hide()
    {
        PostMessageW(impl->window, message_hide, 0, 0);
    }

    void video_window::set_title(std::wstring title)
    {
        {
            std::scoped_lock lock{impl->text_mutex};
            impl->pending_title = std::move(title);
        }
        PostMessageW(impl->window, message_title, 0, 0);
    }

    void video_window::toggle_fullscreen()
    {
        PostMessageW(impl->window, message_toggle_fullscreen, 0, 0);
    }

    void video_window::set_status(std::wstring status)
    {
        {
            std::scoped_lock lock{impl->text_mutex};
            impl->status_text = std::move(status);
        }
        PostMessageW(impl->window, message_tray_update, 0, 0);
    }

    void video_window::set_usb_link(std::wstring text, bool offer_data_guard, bool offer_enable_adapter)
    {
        {
            std::scoped_lock lock{impl->text_mutex};
            impl->usb_link_text = std::move(text);
        }
        impl->data_guard_offer.store(offer_data_guard);
        impl->enable_adapter_offer.store(offer_enable_adapter);
        PostMessageW(impl->window, message_overlay_update, 0, 0);
    }

    void video_window::set_link_preference(bool prefer_usb_link)
    {
        impl->prefer_usb_link.store(prefer_usb_link);
        PostMessageW(impl->window, message_overlay_update, 0, 0);
    }

    void video_window::set_stream_info(std::wstring transport, std::wstring detail)
    {
        {
            std::scoped_lock lock{impl->text_mutex};
            impl->stream_transport = std::move(transport);
            impl->stream_detail = std::move(detail);
        }
        PostMessageW(impl->window, message_overlay_update, 0, 0);
    }

    void video_window::set_device_model(std::wstring model)
    {
        {
            std::scoped_lock lock{impl->text_mutex};
            if (impl->device_model == model)
            {
                return;
            }
            impl->device_model = std::move(model);
        }
        PostMessageW(impl->window, message_device_model, 0, 0);
    }

    void video_window::set_muted(bool muted)
    {
        impl->muted.store(muted);
        PostMessageW(impl->window, message_overlay_update, 0, 0);
    }

    void video_window::set_performance_mode(performance_mode mode)
    {
        impl->mode.store(mode);
    }

    void video_window::set_crop_mode(crop_mode mode)
    {
        impl->crop.store(mode);
    }

    void video_window::set_remote_control(bool wanted, bool ready)
    {
        impl->control_wanted.store(wanted);
        if (impl->control_ready.exchange(ready) != ready)
        {
            PostMessageW(impl->window, message_remote_control, 0, 0);
        }
    }

    void video_window::set_clipboard_sync(bool enabled)
    {
        impl->clipboard_sync.store(enabled);
    }

    void video_window::set_autostart(bool enabled)
    {
        impl->autostart.store(enabled);
    }

    void video_window::set_log_available(bool available)
    {
        impl->log_available.store(available);
    }

    void video_window::set_stream_active(bool active)
    {
        if (impl->stream_active.exchange(active) != active)
        {
            PostMessageW(impl->window, message_keep_awake, 0, 0);
        }
    }

    void video_window::notify(std::wstring title, std::wstring text, std::optional<tray_command> on_click)
    {
        {
            std::scoped_lock lock{impl->text_mutex};
            impl->notify_title = std::move(title);
            impl->notify_text = std::move(text);
            impl->notify_action = on_click;
        }
        PostMessageW(impl->window, message_tray_notify, 0, 0);
    }

    void video_window::notice(std::wstring text)
    {
        {
            std::scoped_lock lock{impl->text_mutex};
            impl->notice_text = std::move(text);
        }
        PostMessageW(impl->window, message_notice, 0, 0);
    }

    bool video_window::visible() const
    {
        return impl->is_visible.load();
    }

    bool video_window::fullscreen() const
    {
        return impl->is_fullscreen.load();
    }
}
