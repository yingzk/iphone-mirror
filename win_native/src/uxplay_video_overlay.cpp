// SPDX-License-Identifier: MIT
module;

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <windowsx.h>
#include <d2d1.h>
#include <dwrite.h>
#include <dwmapi.h>
#include <wrl/client.h>

module uxplay_video_overlay;

import std;
import uxplay_status;
import uxplay_log;
import uxplay_ui_text;

namespace uxplay
{
    namespace
    {
        using Microsoft::WRL::ComPtr;

        constexpr wchar_t overlay_class_name[] = L"uxplay_video_overlay";
        constexpr UINT_PTR idle_timer_id = 1;
        constexpr UINT_PTR fade_timer_id = 2;
        // like a media player: controls leave after a few seconds without movement
        constexpr UINT idle_hide_ms = 3000;
        // hover shell watchdog: keeps the shell visible indefinitely while the
        // pointer rests on it or on the phone's hover border, and fades it out
        // promptly if a mouse-leave was missed
        constexpr UINT top_bar_watch_ms = 250;
        constexpr UINT fade_tick_ms = 15;
        constexpr int fade_in_step = 64;  // ~60 ms
        constexpr int fade_out_step = 24; // ~160 ms
        constexpr float top_bar_fade_in_ms = 180.0F;
        constexpr float top_bar_fade_out_ms = 160.0F;
        // the notice: shown at once, stays this long, then fades like the bar
        constexpr UINT_PTR notice_hold_timer_id = 3;
        constexpr UINT_PTR notice_fade_timer_id = 4;
        constexpr UINT notice_hold_ms = 1800;
        constexpr float notice_height = 40.0F;
        constexpr float notice_padding = 20.0F;
        constexpr float notice_top_margin = 24.0F;

        // layout in device-independent pixels (scaled by the owner's DPI)
        constexpr float bar_height = 84.0F; // the player bar in full screen
        constexpr float row_height = 36.0F;
        constexpr float bottom_margin = 16.0F;
        constexpr float side_margin = 20.0F;
        constexpr float gap = 12.0F;
        constexpr float icon_gap = 4.0F;
        constexpr float icon_button_size = 36.0F;
        constexpr float text_padding = 14.0F;
        // the top bar is thinner: smaller buttons, a narrower margin and
        // tighter text buttons
        constexpr float compact_row_height = 24.0F;
        constexpr float compact_button_size = 26.0F;
        constexpr float compact_text_padding = 8.0F;
        constexpr float compact_side_margin = 10.0F;
        // macOS traffic-light window controls (Close, Minimize, disabled Zoom)
        constexpr float traffic_light_diameter = 12.0F;
        constexpr float traffic_light_step = 20.0F;
        constexpr float traffic_light_margin = 12.0F;

        // Native Windows 11 white frosted-glass (Acrylic) backdrop for the hover shell.
        // Uses SetWindowCompositionAttribute (ACCENT_ENABLE_ACRYLICBLURBEHIND) so
        // the blur stays live even while the shell window has WS_EX_NOACTIVATE,
        // with a fallback to DWMWA_SYSTEMBACKDROP_TYPE (DWMSBT_TRANSIENTWINDOW).
        void apply_frosted_backdrop(HWND hwnd)
        {
            MARGINS const full_frame{-1, -1, -1, -1};
            DwmExtendFrameIntoClientArea(hwnd, &full_frame);
            BOOL const dark = FALSE;
            constexpr DWORD dwmwa_dark_mode = 20;
            DwmSetWindowAttribute(hwnd, dwmwa_dark_mode, &dark, sizeof(dark));
            DWORD const round_corners = 2; // DWMWCP_ROUND
            constexpr DWORD dwmwa_corner_preference = 33;
            DwmSetWindowAttribute(hwnd, dwmwa_corner_preference, &round_corners, sizeof(round_corners));

            struct accent_policy
            {
                int state;
                int flags;
                std::uint32_t gradient_color; // ABGR
                int animation_id;
            };
            struct window_composition_attribute_data
            {
                DWORD attribute;
                void *data;
                std::size_t size;
            };
            using set_composition_fn = BOOL(WINAPI *)(HWND, window_composition_attribute_data *);
            bool applied = false;
            if (HMODULE const user32 = GetModuleHandleW(L"user32.dll"); user32 != nullptr)
            {
                auto const set_attr = reinterpret_cast<set_composition_fn>(
                    reinterpret_cast<void *>(GetProcAddress(user32, "SetWindowCompositionAttribute")));
                if (set_attr != nullptr)
                {
                    // ACCENT_ENABLE_ACRYLICBLURBEHIND (4): white frosted glass with a light
                    // ~40% tint so the blurred desktop shows through
                    accent_policy policy{4, 0, 0x66F4F4F4U, 0};
                    window_composition_attribute_data data{19 /* WCA_ACCENT_POLICY */, &policy, sizeof(policy)};
                    applied = set_attr(hwnd, &data) != FALSE;
                }
            }
            if (!applied)
            {
                int const acrylic = 3; // DWMSBT_TRANSIENTWINDOW
                constexpr DWORD dwmwa_system_backdrop = 38;
                DwmSetWindowAttribute(hwnd, dwmwa_system_backdrop, &acrylic, sizeof(acrylic));
            }
        }
        constexpr float chip_padding = 12.0F;
        constexpr float chip_icon_width = 18.0F;
        constexpr float corner_radius = 8.0F;

        // glyphs shared by Segoe Fluent Icons (Windows 11) and Segoe MDL2 Assets (Windows 10)
        constexpr std::wstring_view glyph_usb = L"";
        constexpr std::wstring_view glyph_wifi = L"";
        constexpr std::wstring_view glyph_fullscreen = L"";
        constexpr std::wstring_view glyph_back_to_window = L"";
        constexpr std::wstring_view glyph_volume = L"";
        constexpr std::wstring_view glyph_mute = L"";
        constexpr std::wstring_view glyph_more = L"";
        constexpr std::wstring_view glyph_shield = L"";

        // "Home" and "TaskView" in both icon fonts
        constexpr std::wstring_view glyph_home = L"";
        constexpr std::wstring_view glyph_app_switcher = L"";

        enum class element
        {
            none,
            prefer_usb,
            wifi_only,
            data_guard,
            enable_adapter,
            capture,
            mute,
            more,
            fullscreen,
            home,
            app_switcher,
            settings,
            minimize,
            close
        };

        struct hit_box
        {
            element id = element::none;
            D2D1_RECT_F rect{};
        };

        D2D1_COLOR_F rgba(float red, float green, float blue, float alpha)
        {
            return D2D1_COLOR_F{red, green, blue, alpha};
        }

        D2D1_COLOR_F white(float alpha)
        {
            return rgba(1.0F, 1.0F, 1.0F, alpha);
        }

        bool contains(D2D1_RECT_F const &rect, float x, float y)
        {
            return x >= rect.left && x < rect.right && y >= rect.top && y < rect.bottom;
        }

        D2D1_ROUNDED_RECT rounded(D2D1_RECT_F rect, float radius)
        {
            return D2D1_ROUNDED_RECT{rect, radius, radius};
        }
    }

    struct video_overlay::state
    {
        HWND owner = nullptr;
        HWND window = nullptr;
        overlay_place place = overlay_place::player;
        std::function<void(overlay_command command)> on_command;
        overlay_model model;

        ComPtr<ID2D1Factory> d2d_factory;
        ComPtr<IDWriteFactory> dwrite_factory;
        ComPtr<ID2D1DCRenderTarget> target;
        ComPtr<ID2D1SolidColorBrush> brush;
        ComPtr<IDWriteTextFormat> label_format;
        ComPtr<IDWriteTextFormat> detail_format;
        ComPtr<IDWriteTextFormat> button_format;
        ComPtr<IDWriteTextFormat> icon_format; // null: no icon font, text labels instead

        HDC memory_dc = nullptr;
        HBITMAP bitmap = nullptr;
        HGDIOBJ previous_bitmap = nullptr;
        int pixel_width = 0;
        int pixel_height = 0;
        float dpi = 96.0F;
        float drawn_dpi = 0.0F;
        POINT position{};

        int alpha = 0;
        float fade_progress = 0.0F;
        ULONGLONG fade_last_tick = 0;
        bool fade_timer_running = false;
        bool shown = false;
        bool fading_out = false;
        bool dragging = false;
        // top_bar: true when the window is maximized or against the monitor's top
        // edge, so only a top strip is shown in front of the owner instead of the
        // full outer frosted shell behind it.
        bool top_bar_strip_only = false;
        int owner_pixel_width = 0;
        int owner_pixel_height = 0;
        int top_bar_pixel_height = 0;
        int frame_pad_pixel = 0;
        int phone_corner_radius_px = 0;
        std::vector<hit_box> boxes;
        element hovered = element::none;
        element pressed = element::none;
        bool pointer_inside = false;

        // the notice (see video_overlay::notice): its own window and surface
        HWND notice_window = nullptr;
        HDC notice_dc = nullptr;
        HBITMAP notice_bitmap = nullptr;
        HGDIOBJ notice_previous_bitmap = nullptr;
        int notice_pixel_width = 0;
        int notice_pixel_height = 0;
        int notice_alpha = 0;
        bool notice_shown = false;

        state() = default;
        state(state const &) = delete;
        state &operator=(state const &) = delete;
        ~state();

        status create_resources();
        status create_target();
        void ensure_surface(int width, int height);
        void release_surface();
        float text_width(std::wstring_view text, IDWriteTextFormat *format) const;
        void draw_text(std::wstring_view text, IDWriteTextFormat *format, D2D1_RECT_F rect, D2D1_COLOR_F color,
                       DWRITE_TEXT_ALIGNMENT alignment);
        float button_width(std::wstring_view fallback_label, bool compact = false) const;
        void draw_icon_button(element id, std::wstring_view glyph, std::wstring_view fallback_label, float right,
                              float top, float &consumed_left, bool enabled = true, bool compact = false,
                              bool light_surface = false);
        void draw_top_bar(float width, float height);
        void finish_draw();
        void draw();
        void present();
        void apply_top_bar_alpha();
        void sync_top_bar_zorder_band() const;
        [[nodiscard]] bool pointer_on_hover_zone() const;
        void follow_owner();
        void update_persistent();
        LRESULT edge_hit(LPARAM lparam) const;
        void show();
        void pointer_left();
        void begin_fade_out();
        void hide_now();
        void show_notice(std::wstring_view text);
        void place_notice();
        void hide_notice();
        void release_notice_surface();
        element hit(LPARAM lparam) const;
        void run(element id);
        LRESULT handle(UINT message, WPARAM wparam, LPARAM lparam);

        static LRESULT CALLBACK procedure(HWND handle_window, UINT message, WPARAM wparam, LPARAM lparam);
    };

    video_overlay::state::~state()
    {
        if (window != nullptr)
        {
            KillTimer(window, idle_timer_id);
            KillTimer(window, fade_timer_id);
            KillTimer(window, notice_hold_timer_id);
            KillTimer(window, notice_fade_timer_id);
            SetWindowLongPtrW(window, GWLP_USERDATA, 0);
            DestroyWindow(window);
        }
        if (notice_window != nullptr)
        {
            SetWindowLongPtrW(notice_window, GWLP_USERDATA, 0);
            DestroyWindow(notice_window);
        }
        release_surface();
        release_notice_surface();
    }

    status video_overlay::state::create_resources()
    {
        if (HRESULT const result = D2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED, __uuidof(ID2D1Factory), nullptr,
                                                     reinterpret_cast<void **>(d2d_factory.GetAddressOf()));
            FAILED(result))
        {
            return std::unexpected(make_hresult_failure("D2D1CreateFactory", result));
        }
        if (HRESULT const result = DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory),
                                                       reinterpret_cast<IUnknown **>(dwrite_factory.GetAddressOf()));
            FAILED(result))
        {
            return std::unexpected(make_hresult_failure("DWriteCreateFactory", result));
        }
        struct format_spec
        {
            ComPtr<IDWriteTextFormat> *format;
            wchar_t const *family;
            DWRITE_FONT_WEIGHT weight;
            float size;
        };
        std::array const specs{format_spec{&label_format, L"Segoe UI", DWRITE_FONT_WEIGHT_SEMI_BOLD, 15.0F},
                               format_spec{&detail_format, L"Segoe UI", DWRITE_FONT_WEIGHT_NORMAL, 13.0F},
                               format_spec{&button_format, L"Segoe UI", DWRITE_FONT_WEIGHT_SEMI_BOLD, 13.0F}};
        for (format_spec const &spec : specs)
        {
            if (HRESULT const result = dwrite_factory->CreateTextFormat(
                    spec.family, nullptr, spec.weight, DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL, spec.size,
                    ui_locale_name().data(), spec.format->GetAddressOf());
                FAILED(result))
            {
                return std::unexpected(make_hresult_failure("IDWriteFactory::CreateTextFormat", result));
            }
        }
        // icon font: Segoe Fluent Icons (Windows 11) or Segoe MDL2 Assets (Windows 10)
        ComPtr<IDWriteFontCollection> fonts;
        if (SUCCEEDED(dwrite_factory->GetSystemFontCollection(fonts.GetAddressOf(), FALSE)))
        {
            for (wchar_t const *family : {L"Segoe Fluent Icons", L"Segoe MDL2 Assets"})
            {
                UINT32 index = 0;
                BOOL exists = FALSE;
                if (SUCCEEDED(fonts->FindFamilyName(family, &index, &exists)) && exists &&
                    SUCCEEDED(dwrite_factory->CreateTextFormat(family, nullptr, DWRITE_FONT_WEIGHT_NORMAL,
                                                               DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL,
                                                               16.0F, ui_locale_name().data(),
                                                               icon_format.GetAddressOf())))
                {
                    break;
                }
            }
        }
        for (IDWriteTextFormat *format : {label_format.Get(), detail_format.Get(), button_format.Get(), icon_format.Get()})
        {
            if (format != nullptr)
            {
                format->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
                format->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
            }
        }
        return create_target();
    }

    status video_overlay::state::create_target()
    {
        target.Reset();
        brush.Reset();
        // software rasterizer: a few redraws of a small bar must not compete
        // with video decode and presentation on the GPU
        D2D1_RENDER_TARGET_PROPERTIES properties{};
        properties.type = D2D1_RENDER_TARGET_TYPE_SOFTWARE;
        properties.pixelFormat = D2D1_PIXEL_FORMAT{DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED};
        properties.usage = D2D1_RENDER_TARGET_USAGE_NONE;
        properties.minLevel = D2D1_FEATURE_LEVEL_DEFAULT;
        if (HRESULT const result = d2d_factory->CreateDCRenderTarget(&properties, target.GetAddressOf()); FAILED(result))
        {
            return std::unexpected(make_hresult_failure("ID2D1Factory::CreateDCRenderTarget", result));
        }
        // a transparent surface has nothing to blend ClearType against
        target->SetTextAntialiasMode(D2D1_TEXT_ANTIALIAS_MODE_GRAYSCALE);
        if (HRESULT const result = target->CreateSolidColorBrush(white(1.0F), brush.GetAddressOf()); FAILED(result))
        {
            return std::unexpected(make_hresult_failure("ID2D1RenderTarget::CreateSolidColorBrush", result));
        }
        return {};
    }

    void video_overlay::state::ensure_surface(int width, int height)
    {
        if (width == pixel_width && height == pixel_height && memory_dc != nullptr)
        {
            return;
        }
        release_surface();
        BITMAPINFO info{};
        info.bmiHeader.biSize = sizeof(info.bmiHeader);
        info.bmiHeader.biWidth = width;
        info.bmiHeader.biHeight = -height; // top-down
        info.bmiHeader.biPlanes = 1;
        info.bmiHeader.biBitCount = 32;
        info.bmiHeader.biCompression = BI_RGB;
        memory_dc = CreateCompatibleDC(nullptr);
        void *bits = nullptr;
        bitmap = memory_dc != nullptr ? CreateDIBSection(memory_dc, &info, DIB_RGB_COLORS, &bits, nullptr, 0) : nullptr;
        if (bitmap == nullptr)
        {
            log::warning("control bar: {}", make_win32_failure("CreateDIBSection", GetLastError()).describe());
            release_surface();
            return;
        }
        previous_bitmap = SelectObject(memory_dc, bitmap);
        pixel_width = width;
        pixel_height = height;
        drawn_dpi = 0.0F; // force a redraw
    }

    void video_overlay::state::release_surface()
    {
        if (memory_dc != nullptr && previous_bitmap != nullptr)
        {
            SelectObject(memory_dc, previous_bitmap);
        }
        if (bitmap != nullptr)
        {
            DeleteObject(bitmap);
        }
        if (memory_dc != nullptr)
        {
            DeleteDC(memory_dc);
        }
        memory_dc = nullptr;
        bitmap = nullptr;
        previous_bitmap = nullptr;
        pixel_width = 0;
        pixel_height = 0;
    }

    float video_overlay::state::text_width(std::wstring_view text, IDWriteTextFormat *format) const
    {
        ComPtr<IDWriteTextLayout> layout;
        if (format == nullptr ||
            FAILED(dwrite_factory->CreateTextLayout(text.data(), static_cast<UINT32>(text.size()), format, 4096.0F,
                                                    64.0F, layout.GetAddressOf())))
        {
            return 0.0F;
        }
        DWRITE_TEXT_METRICS metrics{};
        layout->GetMetrics(&metrics);
        return std::ceil(metrics.widthIncludingTrailingWhitespace);
    }

    void video_overlay::state::draw_text(std::wstring_view text, IDWriteTextFormat *format, D2D1_RECT_F rect,
                                         D2D1_COLOR_F color, DWRITE_TEXT_ALIGNMENT alignment)
    {
        if (format == nullptr)
        {
            return;
        }
        format->SetTextAlignment(alignment);
        brush->SetColor(color);
        target->DrawText(text.data(), static_cast<UINT32>(text.size()), format, rect, brush.Get(),
                         D2D1_DRAW_TEXT_OPTIONS_CLIP);
    }

    float video_overlay::state::button_width(std::wstring_view fallback_label, bool compact) const
    {
        if (icon_format != nullptr)
        {
            return compact ? compact_button_size : icon_button_size;
        }
        return text_width(fallback_label, button_format.Get()) + 2.0F * (compact ? compact_text_padding : text_padding);
    }

    void video_overlay::state::draw_icon_button(element id, std::wstring_view glyph, std::wstring_view fallback_label,
                                                float right, float top, float &consumed_left, bool enabled,
                                                bool compact, bool light_surface)
    {
        float const width = button_width(fallback_label, compact);
        float const height = compact ? compact_row_height : row_height;
        D2D1_RECT_F const rect{right - width, top, right, top + height};
        if (enabled && (hovered == id || pressed == id))
        {
            brush->SetColor(light_surface ? rgba(0.0F, 0.0F, 0.0F, pressed == id ? 0.14F : 0.08F)
                                          : white(pressed == id ? 0.28F : 0.16F));
            target->FillRoundedRectangle(rounded(rect, height / 2.0F), brush.Get());
        }
        D2D1_COLOR_F const color = light_surface ? rgba(0.12F, 0.12F, 0.15F, enabled ? 0.88F : 0.34F)
                                                 : white(enabled ? 0.95F : 0.32F);
        if (icon_format != nullptr)
        {
            draw_text(glyph, icon_format.Get(), rect, color, DWRITE_TEXT_ALIGNMENT_CENTER);
        }
        else
        {
            draw_text(fallback_label, button_format.Get(), rect, color, DWRITE_TEXT_ALIGNMENT_CENTER);
        }
        if (enabled)
        {
            boxes.push_back(hit_box{id, rect});
        }
        consumed_left = rect.left;
    }

    void video_overlay::state::finish_draw()
    {
        HRESULT const result = target->EndDraw();
        if (result == D2DERR_RECREATE_TARGET)
        {
            if (status const recreated = create_target(); !recreated)
            {
                log::warning("control bar: {}", recreated.error().describe());
            }
        }
        drawn_dpi = dpi;
    }

    // The hover white frosted-glass outer shell (macOS iPhone Mirroring style).
    // The background stays transparent (0,0,0,0) so Windows 11 white Acrylic
    // frosted glass shows live across the top title bar, the outer spacing rim
    // around left/right/bottom, and all four curved corners behind the iPhone
    // window, with a crisp 1px neutral-gray border hugging the phone edge that
    // fades in and out together with the shell.
    void video_overlay::state::draw_top_bar(float width, float height)
    {
        float const px = 96.0F / dpi;
        float const bar_h = std::min(height, static_cast<float>(chrome_bar_height_dip));
        float const side_offset = top_bar_strip_only ? 0.0F : static_cast<float>(frame_pad_pixel) * px;
        float const center_y = bar_h / 2.0F;
        float const radius = traffic_light_diameter / 2.0F;
        bool const lights_hovered = hovered == element::close || hovered == element::minimize ||
                                    pressed == element::close || pressed == element::minimize;
        auto const draw_light = [&](float center_x, D2D1_COLOR_F fill, element id)
        {
            D2D1_ELLIPSE const dot{D2D1_POINT_2F{center_x, center_y}, radius, radius};
            brush->SetColor(fill);
            target->FillEllipse(dot, brush.Get());
            brush->SetColor(rgba(0.0F, 0.0F, 0.0F, 0.16F));
            target->DrawEllipse(dot, brush.Get(), 0.75F);
            if (id != element::none)
            {
                boxes.push_back(hit_box{id, D2D1_RECT_F{center_x - 9.0F, 2.0F, center_x + 9.0F, bar_h - 2.0F}});
            }
        };

        float const close_x = side_offset + traffic_light_margin + radius;
        float const min_x = close_x + traffic_light_step;
        float const zoom_x = min_x + traffic_light_step;
        draw_light(close_x,
                   pressed == element::close ? rgba(0.84F, 0.28F, 0.25F, 1.0F) : rgba(1.0F, 0.373F, 0.341F, 1.0F),
                   element::close);
        draw_light(min_x,
                   pressed == element::minimize ? rgba(0.84F, 0.61F, 0.12F, 1.0F) : rgba(0.996F, 0.737F, 0.180F, 1.0F),
                   element::minimize);
        // Zoom/fullscreen is intentionally disabled on the title bar, matching macOS iPhone Mirroring.
        draw_light(zoom_x, rgba(0.0F, 0.0F, 0.0F, 0.14F), element::none);

        if (lights_hovered)
        {
            // × inside the red Close button
            brush->SetColor(rgba(0.30F, 0.03F, 0.02F, 0.90F));
            constexpr float mark = 2.6F;
            target->DrawLine(D2D1_POINT_2F{close_x - mark, center_y - mark},
                             D2D1_POINT_2F{close_x + mark, center_y + mark}, brush.Get(), 1.25F);
            target->DrawLine(D2D1_POINT_2F{close_x + mark, center_y - mark},
                             D2D1_POINT_2F{close_x - mark, center_y + mark}, brush.Get(), 1.25F);
            // − inside the yellow Minimize button
            brush->SetColor(rgba(0.35F, 0.22F, 0.01F, 0.90F));
            target->DrawLine(D2D1_POINT_2F{min_x - 3.0F, center_y}, D2D1_POINT_2F{min_x + 3.0F, center_y},
                             brush.Get(), 1.25F);
        }

        // Right cluster: Home Screen button only (dark ink on white frosted glass)
        float const top = (bar_h - compact_row_height) / 2.0F;
        bool const active = model.phone_mode;
        float const right = width - side_offset - compact_side_margin;
        float edge = right;
        draw_icon_button(element::home, glyph_home, ui_string(ui_text::phone_home), right, top, edge, active, true,
                         true);

        // 1px neutral-gray border hugging the phone's exact rounded edge,
        // visible only while this frosted shell is shown.
        brush->SetColor(rgba(0.58F, 0.59F, 0.62F, 0.85F));
        if (top_bar_strip_only)
        {
            float const y = height - 0.5F * px;
            target->DrawLine(D2D1_POINT_2F{0.0F, y}, D2D1_POINT_2F{width, y}, brush.Get(), px);
        }
        else if (owner_pixel_width > 0 && owner_pixel_height > 0)
        {
            // Centered 0.25px outside the phone contour with 1.5px stroke width:
            // [-0.5px, 0px] sits under the phone's anti-aliased corner edge (no
            // white fringe), while [0px, +1.0px] renders as an exact 1-pixel
            // border separating the phone screen from the frosted outer rim.
            float const pad = static_cast<float>(frame_pad_pixel);
            float const top_y = static_cast<float>(top_bar_pixel_height);
            float const ow = static_cast<float>(owner_pixel_width);
            float const oh = static_cast<float>(owner_pixel_height);
            D2D1_RECT_F const phone_border{(pad - 0.25F) * px, (top_y - 0.25F) * px, (pad + ow + 0.25F) * px,
                                           (top_y + oh + 0.25F) * px};
            if (phone_corner_radius_px > 0)
            {
                float const border_radius = (static_cast<float>(phone_corner_radius_px) + 0.25F) * px;
                target->DrawRoundedRectangle(rounded(phone_border, border_radius), brush.Get(), 1.5F * px);
            }
            else
            {
                target->DrawRectangle(phone_border, brush.Get(), 1.5F * px);
            }
        }
    }

    void video_overlay::state::draw()
    {
        if (memory_dc == nullptr || target == nullptr)
        {
            return;
        }
        RECT const bounds{0, 0, pixel_width, pixel_height};
        if (FAILED(target->BindDC(memory_dc, &bounds)))
        {
            return;
        }
        target->SetDpi(dpi, dpi);
        float const width = static_cast<float>(pixel_width) * 96.0F / dpi;
        float const height = static_cast<float>(pixel_height) * 96.0F / dpi;
        boxes.clear();

        target->BeginDraw();
        target->Clear(rgba(0.0F, 0.0F, 0.0F, 0.0F));

        if (place == overlay_place::top_bar)
        {
            draw_top_bar(width, height);
            finish_draw();
            return;
        }
        if (model.phone_mode)
        {
            // top bar: dark at the top, fading out downwards
            std::array const stops{D2D1_GRADIENT_STOP{0.0F, rgba(0.0F, 0.0F, 0.0F, 0.62F)},
                                   D2D1_GRADIENT_STOP{0.55F, rgba(0.0F, 0.0F, 0.0F, 0.24F)},
                                   D2D1_GRADIENT_STOP{1.0F, rgba(0.0F, 0.0F, 0.0F, 0.0F)}};
            ComPtr<ID2D1GradientStopCollection> collection;
            ComPtr<ID2D1LinearGradientBrush> gradient;
            if (SUCCEEDED(target->CreateGradientStopCollection(stops.data(), static_cast<UINT32>(stops.size()),
                                                               collection.GetAddressOf())) &&
                SUCCEEDED(target->CreateLinearGradientBrush(
                    D2D1_LINEAR_GRADIENT_BRUSH_PROPERTIES{D2D1_POINT_2F{0.0F, 0.0F},
                                                          D2D1_POINT_2F{0.0F, height}},
                    collection.Get(), gradient.GetAddressOf())))
            {
                target->FillRectangle(D2D1_RECT_F{0.0F, 0.0F, width, height}, gradient.Get());
            }
            float const top = bottom_margin;
            std::wstring_view const home_label = ui_string(ui_text::phone_home);
            std::wstring_view const switcher_label = ui_string(ui_text::app_switcher);
            std::wstring_view const more_label = ui_string(ui_text::more);
            // buttons from the left; the rest of the bar is a drag area
            float left = side_margin;
            float right = left + button_width(home_label);
            draw_icon_button(element::home, glyph_home, home_label, right, top, left);
            left = right + icon_gap;
            right = left + button_width(switcher_label);
            draw_icon_button(element::app_switcher, glyph_app_switcher, switcher_label, right, top, left);
            left = right + icon_gap;
            right = left + button_width(more_label);
            draw_icon_button(element::more, glyph_more, more_label, right, top, left);
            finish_draw();
            return;
        }

        // backdrop: transparent at the top, dark at the bottom (keeps the video visible)
        std::array const stops{D2D1_GRADIENT_STOP{0.0F, rgba(0.0F, 0.0F, 0.0F, 0.0F)},
                               D2D1_GRADIENT_STOP{0.45F, rgba(0.0F, 0.0F, 0.0F, 0.32F)},
                               D2D1_GRADIENT_STOP{1.0F, rgba(0.0F, 0.0F, 0.0F, 0.78F)}};
        ComPtr<ID2D1GradientStopCollection> collection;
        ComPtr<ID2D1LinearGradientBrush> gradient;
        if (SUCCEEDED(target->CreateGradientStopCollection(stops.data(), static_cast<UINT32>(stops.size()),
                                                           collection.GetAddressOf())) &&
            SUCCEEDED(target->CreateLinearGradientBrush(
                D2D1_LINEAR_GRADIENT_BRUSH_PROPERTIES{D2D1_POINT_2F{0.0F, 0.0F}, D2D1_POINT_2F{0.0F, height}},
                collection.Get(), gradient.GetAddressOf())))
        {
            target->FillRectangle(D2D1_RECT_F{0.0F, 0.0F, width, height}, gradient.Get());
        }

        float const top = height - bottom_margin - row_height;
        float const bottom = top + row_height;

        // what fits: icons always; then the alert chips, the link switch, the
        // stream label, the stream detail
        // labels in the interface language: widths are measured, so longer
        // English labels push lower-priority elements out instead of clipping
        std::wstring_view const fullscreen_label =
            ui_string(model.fullscreen ? ui_text::exit_full_screen : ui_text::full_screen);
        std::wstring_view const more_label = ui_string(ui_text::more);
        std::wstring_view const mute_label = ui_string(model.muted ? ui_text::unmute : ui_text::mute);
        std::wstring_view const prefer_usb_label = ui_string(ui_text::prefer_usb_link);
        std::wstring_view const wifi_only_label = ui_string(ui_text::wifi_only);
        float const segment_one = text_width(prefer_usb_label, button_format.Get()) + 2.0F * text_padding;
        float const segment_two = text_width(wifi_only_label, button_format.Get()) + 2.0F * text_padding;
        float const segmented_width = segment_one + segment_two + 4.0F;
        auto chip_width = [this](std::wstring_view label)
        {
            return text_width(label, button_format.Get()) + chip_icon_width + 6.0F + 2.0F * chip_padding;
        };
        float const icons_width = button_width(fullscreen_label) + button_width(more_label) +
                                  button_width(mute_label) + 2.0F * icon_gap;
        float chips_width = 0.0F;
        if (model.offer_enable_adapter)
        {
            chips_width += chip_width(ui_string(ui_text::enable_usb_adapter)) + gap;
        }
        if (model.offer_data_guard)
        {
            chips_width += chip_width(ui_string(ui_text::protect_mobile_data)) + gap;
        }
        float const label_width = model.transport.empty()
                                      ? 0.0F
                                      : (icon_format != nullptr ? 26.0F : 0.0F) +
                                            text_width(model.transport, label_format.Get());
        float const detail_width = model.detail.empty() ? 0.0F : 10.0F + text_width(model.detail, detail_format.Get());
        float const available = width - 2.0F * side_margin;
        bool const show_chips = icons_width + chips_width <= available;
        bool const show_segmented = show_chips && icons_width + chips_width + segmented_width + gap <= available;
        bool const show_label = show_segmented && icons_width + chips_width + segmented_width + gap + label_width +
                                                          gap <=
                                                      available;
        bool const show_detail = show_label && icons_width + chips_width + segmented_width + gap + label_width +
                                                         detail_width + gap <=
                                                     available;

        // right cluster, from the right edge
        float right = width - side_margin;
        float left_edge = right;
        draw_icon_button(element::fullscreen, model.fullscreen ? glyph_back_to_window : glyph_fullscreen,
                         fullscreen_label, right, top, left_edge);
        right = left_edge - icon_gap;
        draw_icon_button(element::more, glyph_more, more_label, right, top, left_edge);
        right = left_edge - icon_gap;
        draw_icon_button(element::mute, model.muted ? glyph_mute : glyph_volume, mute_label, right, top, left_edge);
        right = left_edge - gap;

        if (show_segmented)
        {
            D2D1_RECT_F const container{right - segmented_width, top, right, bottom};
            brush->SetColor(white(0.14F));
            target->FillRoundedRectangle(rounded(container, corner_radius), brush.Get());
            D2D1_RECT_F const first{container.left + 2.0F, top + 2.0F, container.left + 2.0F + segment_one, bottom - 2.0F};
            D2D1_RECT_F const second{first.right, top + 2.0F, first.right + segment_two, bottom - 2.0F};
            auto segment = [this](element id, D2D1_RECT_F rect, std::wstring_view label, bool selected)
            {
                if (selected)
                {
                    brush->SetColor(white(0.92F));
                    target->FillRoundedRectangle(rounded(rect, corner_radius - 2.0F), brush.Get());
                }
                else if (hovered == id || pressed == id)
                {
                    brush->SetColor(white(pressed == id ? 0.24F : 0.14F));
                    target->FillRoundedRectangle(rounded(rect, corner_radius - 2.0F), brush.Get());
                }
                draw_text(label, button_format.Get(), rect,
                          selected ? rgba(0.08F, 0.08F, 0.08F, 1.0F) : white(0.88F), DWRITE_TEXT_ALIGNMENT_CENTER);
                boxes.push_back(hit_box{id, rect});
            };
            segment(element::prefer_usb, first, prefer_usb_label, model.prefer_usb_link);
            segment(element::wifi_only, second, wifi_only_label, !model.prefer_usb_link);
            right = container.left - gap;
        }

        if (show_chips)
        {
            auto chip = [&](element id, std::wstring_view label)
            {
                float const chip_w = chip_width(label);
                D2D1_RECT_F const rect{right - chip_w, top + 3.0F, right, bottom - 3.0F};
                brush->SetColor(rgba(0.98F, 0.72F, 0.18F, hovered == id || pressed == id ? 1.0F : 0.92F));
                target->FillRoundedRectangle(rounded(rect, (rect.bottom - rect.top) / 2.0F), brush.Get());
                D2D1_RECT_F const icon_rect{rect.left + chip_padding, rect.top, rect.left + chip_padding + chip_icon_width,
                                            rect.bottom};
                if (icon_format != nullptr)
                {
                    draw_text(glyph_shield, icon_format.Get(), icon_rect, rgba(0.1F, 0.08F, 0.0F, 1.0F),
                              DWRITE_TEXT_ALIGNMENT_CENTER);
                }
                D2D1_RECT_F const text_rect{icon_rect.right + 6.0F, rect.top, rect.right - chip_padding, rect.bottom};
                draw_text(label, button_format.Get(), text_rect, rgba(0.1F, 0.08F, 0.0F, 1.0F),
                          DWRITE_TEXT_ALIGNMENT_LEADING);
                boxes.push_back(hit_box{id, rect});
                right = rect.left - gap;
            };
            if (model.offer_data_guard)
            {
                chip(element::data_guard, ui_string(ui_text::protect_mobile_data));
            }
            if (model.offer_enable_adapter)
            {
                chip(element::enable_adapter, ui_string(ui_text::enable_usb_adapter));
            }
        }

        // left cluster: which link carries the mirror, and the stream size
        if (show_label)
        {
            float x = side_margin;
            if (icon_format != nullptr)
            {
                draw_text(model.transport == L"USB" ? glyph_usb : glyph_wifi, icon_format.Get(),
                          D2D1_RECT_F{x, top, x + 20.0F, bottom}, white(0.92F), DWRITE_TEXT_ALIGNMENT_CENTER);
                x += 26.0F;
            }
            float const transport_width = text_width(model.transport, label_format.Get());
            draw_text(model.transport, label_format.Get(), D2D1_RECT_F{x, top, x + transport_width + 2.0F, bottom},
                      white(0.96F), DWRITE_TEXT_ALIGNMENT_LEADING);
            x += transport_width + 10.0F;
            if (show_detail)
            {
                draw_text(model.detail, detail_format.Get(), D2D1_RECT_F{x, top, right, bottom}, white(0.62F),
                          DWRITE_TEXT_ALIGNMENT_LEADING);
            }
        }

        finish_draw();
    }

    void video_overlay::state::present()
    {
        if (memory_dc == nullptr)
        {
            return;
        }
        if (place == overlay_place::top_bar)
        {
            InvalidateRect(window, nullptr, FALSE);
            UpdateWindow(window);
            return;
        }
        BLENDFUNCTION blend{};
        blend.BlendOp = AC_SRC_OVER;
        blend.SourceConstantAlpha = static_cast<BYTE>(std::clamp(alpha, 0, 255));
        blend.AlphaFormat = AC_SRC_ALPHA;
        POINT source{0, 0};
        SIZE size{pixel_width, pixel_height};
        UpdateLayeredWindow(window, nullptr, &position, &size, memory_dc, &source, 0, &blend, ULW_ALPHA);
    }

    void video_overlay::state::apply_top_bar_alpha()
    {
        float const t = std::clamp(fade_progress, 0.0F, 1.0F);
        float const eased = t * t * (3.0F - 2.0F * t); // smoothstep ease-in-out
        alpha = std::clamp(static_cast<int>(std::lround(eased * 255.0F)), 0, 255);
        SetLayeredWindowAttributes(window, 0, static_cast<BYTE>(alpha), LWA_ALPHA);
    }

    void video_overlay::state::sync_top_bar_zorder_band() const
    {
        bool const owner_topmost = (GetWindowLongPtrW(owner, GWL_EXSTYLE) & WS_EX_TOPMOST) != 0;
        bool const self_topmost = (GetWindowLongPtrW(window, GWL_EXSTYLE) & WS_EX_TOPMOST) != 0;
        if (owner_topmost != self_topmost)
        {
            SetWindowPos(window, owner_topmost ? HWND_TOPMOST : HWND_NOTOPMOST, 0, 0, 0, 0,
                         SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
        }
    }

    // Whether the screen pointer currently sits over the hover shell (top bar,
    // outer 1px border) or over the owner's hover trigger zone (top strip,
    // resize edges, or any of the four rounded corners).
    bool video_overlay::state::pointer_on_hover_zone() const
    {
        if (!IsWindowVisible(owner) || IsIconic(owner) != FALSE)
        {
            return false;
        }
        POINT cursor{};
        GetCursorPos(&cursor);
        POINT origin{0, 0};
        ClientToScreen(owner, &origin);
        RECT client{};
        GetClientRect(owner, &client);
        int const dpi_int = static_cast<int>(GetDpiForWindow(owner));
        int const bar_px = MulDiv(chrome_bar_height_dip, dpi_int, 96);
        int const pad_px = MulDiv(chrome_frame_pad_dip, dpi_int, 96);
        MONITORINFO info{};
        info.cbSize = sizeof(info);
        bool const have_monitor = GetMonitorInfoW(MonitorFromWindow(owner, MONITOR_DEFAULTTONEAREST), &info) != FALSE;
        bool const strip_only = IsZoomed(owner) != FALSE || (have_monitor && origin.y - bar_px < info.rcMonitor.top);
        if (strip_only)
        {
            int const top = have_monitor ? std::max(origin.y, info.rcMonitor.top) : origin.y;
            return cursor.x >= origin.x && cursor.x < origin.x + client.right && cursor.y >= top &&
                   cursor.y < top + bar_px;
        }
        bool const in_outer = cursor.x >= origin.x - pad_px && cursor.x < origin.x + client.right + pad_px &&
                              cursor.y >= origin.y - bar_px && cursor.y < origin.y + client.bottom + pad_px;
        if (!in_outer)
        {
            return false;
        }
        bool const in_owner = cursor.x >= origin.x && cursor.x < origin.x + client.right && cursor.y >= origin.y &&
                              cursor.y < origin.y + client.bottom;
        if (!in_owner)
        {
            return true;
        }
        LONG const cx = cursor.x - origin.x;
        LONG const cy = cursor.y - origin.y;
        int const side_band = std::max(6, MulDiv(8, dpi_int, 96));
        if (cy < bar_px || cx < side_band || cx >= client.right - side_band || cy >= client.bottom - side_band)
        {
            return true;
        }
        if (IsZoomed(owner) == FALSE && model.corner_ratio > 0.0)
        {
            double const radius = std::min(client.right, client.bottom) * model.corner_ratio;
            if (radius > 1.0)
            {
                double const half_w = client.right * 0.5;
                double const half_h = client.bottom * 0.5;
                double const dx = std::max(std::abs(cx + 0.5 - half_w) - (half_w - radius), 0.0);
                double const dy = std::max(std::abs(cy + 0.5 - half_h) - (half_h - radius), 0.0);
                if (dx * dx + dy * dy >= (radius - 2.0) * (radius - 2.0))
                {
                    return true;
                }
            }
        }
        return false;
    }

    void video_overlay::state::follow_owner()
    {
        if (!IsWindowVisible(owner) || IsIconic(owner) != FALSE)
        {
            hide_now();
            return;
        }
        RECT client{};
        GetClientRect(owner, &client);
        POINT origin{0, 0};
        ClientToScreen(owner, &origin);
        int const dpi_int = static_cast<int>(GetDpiForWindow(owner));
        dpi = static_cast<float>(dpi_int);
        int width = static_cast<int>(client.right);
        int height = 0;
        POINT const before = position;
        int const before_w = pixel_width;
        int const before_h = pixel_height;
        if (place == overlay_place::top_bar)
        {
            int const top_px = MulDiv(chrome_bar_height_dip, dpi_int, 96);
            int const pad_px = MulDiv(chrome_frame_pad_dip, dpi_int, 96);
            MONITORINFO info{};
            info.cbSize = sizeof(info);
            bool const have_monitor =
                GetMonitorInfoW(MonitorFromWindow(owner, MONITOR_DEFAULTTONEAREST), &info) != FALSE;
            bool const zoomed = IsZoomed(owner) != FALSE;
            bool const strip_only = zoomed || (have_monitor && origin.y - top_px < info.rcMonitor.top);
            int const new_owner_w = static_cast<int>(client.right);
            int const new_owner_h = static_cast<int>(client.bottom);
            int const new_radius_px =
                (!strip_only && !zoomed && model.corner_ratio > 0.0)
                    ? static_cast<int>(std::lround(std::min(new_owner_w, new_owner_h) * model.corner_ratio))
                    : 0;
            if (strip_only != top_bar_strip_only || new_owner_w != owner_pixel_width ||
                new_owner_h != owner_pixel_height || top_px != top_bar_pixel_height || pad_px != frame_pad_pixel ||
                new_radius_px != phone_corner_radius_px)
            {
                top_bar_strip_only = strip_only;
                owner_pixel_width = new_owner_w;
                owner_pixel_height = new_owner_h;
                top_bar_pixel_height = top_px;
                frame_pad_pixel = pad_px;
                phone_corner_radius_px = new_radius_px;
                drawn_dpi = 0.0F; // force redraw for geometry/border change
            }
            if (strip_only)
            {
                position = POINT{origin.x, have_monitor ? std::max(origin.y, info.rcMonitor.top) : origin.y};
                width = new_owner_w;
                height = top_px;
            }
            else
            {
                // White frosted-glass outer shell sitting directly behind the
                // rounded iPhone window: top title bar + outer spacing rim on
                // left, right and bottom + all four curved corners.
                position = POINT{origin.x - pad_px, origin.y - top_px};
                width = new_owner_w + 2 * pad_px;
                height = new_owner_h + top_px + pad_px;
            }
        }
        else
        {
            int const bar_pixels = static_cast<int>(std::lround(bar_height * dpi / 96.0F));
            height = std::min(static_cast<int>(client.bottom), bar_pixels);
            position = POINT{origin.x, model.phone_mode ? origin.y : origin.y + client.bottom - height};
        }
        if (width <= 0 || height <= 0)
        {
            hide_now();
            return;
        }
        ensure_surface(width, height); // a new size forces a redraw
        if (shown)
        {
            if (place == overlay_place::top_bar)
            {
                bool const need_draw = drawn_dpi != dpi;
                if (need_draw)
                {
                    draw();
                }
                sync_top_bar_zorder_band();
                bool const owner_topmost = (GetWindowLongPtrW(owner, GWL_EXSTYLE) & WS_EX_TOPMOST) != 0;
                HWND const insert_after = top_bar_strip_only ? (owner_topmost ? HWND_TOPMOST : HWND_TOP) : owner;
                bool const pos_changed = before.x != position.x || before.y != position.y;
                bool const size_changed = before_w != pixel_width || before_h != pixel_height;
                bool const zorder_ok = top_bar_strip_only ? (GetWindow(window, GW_HWNDNEXT) == owner)
                                                          : (GetWindow(owner, GW_HWNDNEXT) == window);
                UINT flags = SWP_NOACTIVATE;
                if (!pos_changed)
                {
                    flags |= SWP_NOMOVE;
                }
                if (!size_changed)
                {
                    flags |= SWP_NOSIZE;
                }
                if (zorder_ok)
                {
                    flags |= SWP_NOZORDER;
                }
                if (pos_changed || size_changed || !zorder_ok)
                {
                    SetWindowPos(window, insert_after, position.x, position.y, pixel_width, pixel_height, flags);
                }
                if (need_draw)
                {
                    present();
                }
            }
            else
            {
                if (drawn_dpi != dpi)
                {
                    draw();
                    present();
                }
                else if (before.x != position.x || before.y != position.y)
                {
                    SetWindowPos(window, nullptr, position.x, position.y, 0, 0,
                                 SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE | SWP_NOOWNERZORDER);
                }
            }
        }
    }

    // The title bar and the bottom bar belong to the windowed picture (not to
    // a crop being framed, not to full screen).  They have no background and
    // stay hidden until the pointer comes over them (show()); while they are
    // shown they follow the window.
    void video_overlay::state::update_persistent()
    {
        if (!model.chrome_visible || !IsWindowVisible(owner) || IsIconic(owner) != FALSE)
        {
            hide_now();
            return;
        }
        if (shown)
        {
            follow_owner();
        }
    }

    void video_overlay::state::show()
    {
        if (place != overlay_place::player && !model.chrome_visible)
        {
            return; // the persistent bars are only for the windowed picture
        }
        if (!IsWindowVisible(owner) || IsIconic(owner) != FALSE)
        {
            return;
        }
        fading_out = false;
        if (!shown)
        {
            shown = true;
            alpha = 0;
            fade_progress = 0.0F;
            fade_last_tick = GetTickCount64();
            follow_owner();
            draw();
            if (place == overlay_place::top_bar)
            {
                SetLayeredWindowAttributes(window, 0, 0, LWA_ALPHA);
                sync_top_bar_zorder_band();
                bool const owner_topmost = (GetWindowLongPtrW(owner, GWL_EXSTYLE) & WS_EX_TOPMOST) != 0;
                HWND const insert_after = top_bar_strip_only ? (owner_topmost ? HWND_TOPMOST : HWND_TOP) : owner;
                SetWindowPos(window, insert_after, position.x, position.y, pixel_width, pixel_height,
                             SWP_NOACTIVATE | SWP_SHOWWINDOW);
                present();
                fade_timer_running = true;
                SetTimer(window, fade_timer_id, fade_tick_ms, nullptr);
            }
            else
            {
                present();
                ShowWindow(window, SW_SHOWNOACTIVATE);
            }
        }
        else if (place == overlay_place::top_bar && fade_progress < 1.0F && !fade_timer_running)
        {
            fade_last_tick = GetTickCount64();
            fade_timer_running = true;
            SetTimer(window, fade_timer_id, fade_tick_ms, nullptr);
        }
        if (place == overlay_place::player && alpha < 255)
        {
            SetTimer(window, fade_timer_id, fade_tick_ms, nullptr);
        }
        SetTimer(window, idle_timer_id, place == overlay_place::top_bar ? top_bar_watch_ms : idle_hide_ms, nullptr);
        if (place != overlay_place::player && !pointer_inside)
        {
            // shown under a pointer that rests on it: it stays while the
            // pointer is there (the owner's mouse move that showed it was the
            // last one this window saw)
            POINT cursor{};
            RECT bounds{};
            GetCursorPos(&cursor);
            GetWindowRect(window, &bounds);
            if (PtInRect(&bounds, cursor))
            {
                pointer_inside = true;
                TRACKMOUSEEVENT track{};
                track.cbSize = sizeof(track);
                track.dwFlags = TME_LEAVE;
                track.hwndTrack = window;
                TrackMouseEvent(&track);
            }
        }
    }

    void video_overlay::state::begin_fade_out()
    {
        if (!shown)
        {
            return;
        }
        fading_out = true;
        if (place == overlay_place::top_bar)
        {
            if (!fade_timer_running)
            {
                fade_last_tick = GetTickCount64();
                fade_timer_running = true;
                SetTimer(window, fade_timer_id, fade_tick_ms, nullptr);
            }
            return;
        }
        SetTimer(window, fade_timer_id, fade_tick_ms, nullptr);
    }

    // The hover outer shell belongs to the pointer: it fades in while the
    // pointer is on it or on the owner's outer border and fades out smoothly
    // when the pointer moves back into the screen or leaves.
    void video_overlay::state::pointer_left()
    {
        if (place == overlay_place::player || !shown || fading_out || dragging || pressed != element::none)
        {
            return;
        }
        HWND const capture = GetCapture();
        if (capture != nullptr && capture != window)
        {
            return; // the window is being dragged by its bar: the bar stays with it
        }
        pointer_inside = false;
        KillTimer(window, idle_timer_id);
        begin_fade_out();
    }

    void video_overlay::state::hide_now()
    {
        KillTimer(window, idle_timer_id);
        KillTimer(window, fade_timer_id);
        fade_timer_running = false;
        if (shown)
        {
            if (place == overlay_place::top_bar)
            {
                SetLayeredWindowAttributes(window, 0, 0, LWA_ALPHA);
            }
            ShowWindow(window, SW_HIDE);
        }
        shown = false;
        fading_out = false;
        dragging = false;
        alpha = 0;
        fade_progress = 0.0F;
        hovered = element::none;
        pressed = element::none;
        pointer_inside = false;
    }

    element video_overlay::state::hit(LPARAM lparam) const
    {
        float const x = static_cast<float>(GET_X_LPARAM(lparam)) * 96.0F / dpi;
        float const y = static_cast<float>(GET_Y_LPARAM(lparam)) * 96.0F / dpi;
        for (hit_box const &box : boxes)
        {
            if (contains(box.rect, x, y))
            {
                return box.id;
            }
        }
        return element::none;
    }

    // What a press on the outer frosted shell's empty part means: only the very
    // outermost perimeter lip resizes the window, while dragging anywhere else
    // along the top bar, left/right/bottom frosted border or four curved
    // corners moves the window (HTCAPTION).
    LRESULT video_overlay::state::edge_hit(LPARAM lparam) const
    {
        float const px = 96.0F / dpi;
        float const x = static_cast<float>(GET_X_LPARAM(lparam)) * px;
        float const y = static_cast<float>(GET_Y_LPARAM(lparam)) * px;
        float const width = static_cast<float>(pixel_width) * px;
        float const height = static_cast<float>(pixel_height) * px;
        if (IsZoomed(owner) != FALSE)
        {
            return HTCAPTION;
        }
        constexpr float resize_lip = 3.5F;
        constexpr float corner_arm = 14.0F;
        bool const at_left = x < resize_lip;
        bool const at_right = x >= width - resize_lip;
        bool const at_top = y < resize_lip;
        bool const at_bottom = !top_bar_strip_only && y >= height - resize_lip;
        bool const near_left = x < corner_arm;
        bool const near_right = x >= width - corner_arm;
        bool const near_top = y < corner_arm;
        bool const near_bottom = !top_bar_strip_only && y >= height - corner_arm;
        if ((at_top && near_left) || (at_left && near_top))
        {
            return HTTOPLEFT;
        }
        if ((at_top && near_right) || (at_right && near_top))
        {
            return HTTOPRIGHT;
        }
        if ((at_bottom && near_left) || (at_left && near_bottom))
        {
            return HTBOTTOMLEFT;
        }
        if ((at_bottom && near_right) || (at_right && near_bottom))
        {
            return HTBOTTOMRIGHT;
        }
        if (at_top)
        {
            return HTTOP;
        }
        if (at_bottom)
        {
            return HTBOTTOM;
        }
        if (at_left)
        {
            return HTLEFT;
        }
        if (at_right)
        {
            return HTRIGHT;
        }
        return HTCAPTION;
    }

    void video_overlay::state::run(element id)
    {
        if (!on_command)
        {
            return;
        }
        switch (id)
        {
        case element::prefer_usb:
            if (!model.prefer_usb_link)
            {
                on_command(overlay_command::prefer_usb_link);
            }
            break;
        case element::wifi_only:
            if (model.prefer_usb_link)
            {
                on_command(overlay_command::wifi_only);
            }
            break;
        case element::data_guard:
            on_command(overlay_command::apply_data_guard);
            break;
        case element::enable_adapter:
            on_command(overlay_command::enable_link_adapter);
            break;
        case element::mute:
            on_command(overlay_command::toggle_mute);
            break;
        case element::capture:
            on_command(overlay_command::save_screenshot);
            break;
        case element::more:
            on_command(overlay_command::open_menu);
            break;
        case element::fullscreen:
            on_command(overlay_command::toggle_fullscreen);
            break;
        case element::home:
            on_command(overlay_command::phone_home);
            break;
        case element::app_switcher:
            on_command(overlay_command::app_switcher);
            break;
        case element::settings:
            on_command(overlay_command::open_menu);
            break;
        case element::minimize:
            on_command(overlay_command::minimize_window);
            break;
        case element::close:
            on_command(overlay_command::close_window);
            break;
        case element::none:
            break;
        }
    }

    LRESULT video_overlay::state::handle(UINT message, WPARAM wparam, LPARAM lparam)
    {
        switch (message)
        {
        case WM_MOUSEACTIVATE:
            return MA_NOACTIVATE; // keep keyboard focus (F11, Esc) on the video window
        case WM_NCACTIVATE:
            if (place == overlay_place::top_bar)
            {
                return DefWindowProcW(window, message, TRUE, lparam);
            }
            break;
        case WM_ERASEBKGND:
            if (place == overlay_place::top_bar)
            {
                return 1;
            }
            break;
        case WM_PAINT:
            if (place == overlay_place::top_bar)
            {
                PAINTSTRUCT paint{};
                HDC const hdc = BeginPaint(window, &paint);
                if (memory_dc != nullptr)
                {
                    BitBlt(hdc, 0, 0, pixel_width, pixel_height, memory_dc, 0, 0, SRCCOPY);
                }
                EndPaint(window, &paint);
                return 0;
            }
            break;
        case WM_SETCURSOR:
            if (place != overlay_place::player)
            {
                if (hovered != element::none)
                {
                    SetCursor(LoadCursorW(nullptr, IDC_HAND));
                    return TRUE;
                }
                POINT cursor{};
                GetCursorPos(&cursor);
                ScreenToClient(window, &cursor);
                LRESULT const code = edge_hit(MAKELPARAM(cursor.x, cursor.y));
                wchar_t const *shape = IDC_ARROW;
                if (code == HTTOP || code == HTBOTTOM)
                {
                    shape = IDC_SIZENS;
                }
                else if (code == HTLEFT || code == HTRIGHT)
                {
                    shape = IDC_SIZEWE;
                }
                else if (code == HTTOPLEFT || code == HTBOTTOMRIGHT)
                {
                    shape = IDC_SIZENWSE;
                }
                else if (code == HTTOPRIGHT || code == HTBOTTOMLEFT)
                {
                    shape = IDC_SIZENESW;
                }
                SetCursor(LoadCursorW(nullptr, shape));
                return TRUE;
            }
            SetCursor(LoadCursorW(nullptr, hovered != element::none ? IDC_HAND : IDC_ARROW));
            return TRUE;
        case WM_MOUSEMOVE:
        {
            if (!pointer_inside)
            {
                pointer_inside = true;
                TRACKMOUSEEVENT track{};
                track.cbSize = sizeof(track);
                track.dwFlags = TME_LEAVE;
                track.hwndTrack = window;
                TrackMouseEvent(&track);
            }
            show(); // cancels a fade-out, restarts the idle timer
            element const now = hit(lparam);
            if (now != hovered)
            {
                hovered = now;
                draw();
                present();
            }
            return 0;
        }
        case WM_MOUSELEAVE:
            pointer_inside = false;
            if (hovered != element::none || pressed != element::none)
            {
                hovered = element::none;
                pressed = element::none;
                draw();
                present();
            }
            if (place == overlay_place::player)
            {
                SetTimer(window, idle_timer_id, idle_hide_ms, nullptr);
            }
            else if (!dragging && !pointer_on_hover_zone())
            {
                pointer_left();
            }
            return 0;
        case WM_LBUTTONDOWN:
            if (place != overlay_place::player && hit(lparam) == element::none)
            {
                // the empty part of the top bar: a resize edge or a drag; keep
                // the frosted shell visible throughout the modal move/size loop
                LRESULT const code = edge_hit(lparam);
                POINT cursor{};
                GetCursorPos(&cursor);
                ReleaseCapture(); // the loop takes the mouse only when nothing holds it
                // An inactive owner moved from a non-activating popup drags with
                // heavy lag (DWM throttles the background window and the dim
                // layer stays in play): activate it before the move loop starts.
                if (GetForegroundWindow() != owner)
                {
                    SetForegroundWindow(owner);
                }
                bool const was_dragging = std::exchange(dragging, true);
                SendMessageW(owner, WM_NCLBUTTONDOWN, static_cast<WPARAM>(code), MAKELPARAM(cursor.x, cursor.y));
                dragging = was_dragging;
                if (shown)
                {
                    if (pointer_on_hover_zone())
                    {
                        show();
                    }
                    else
                    {
                        pointer_left();
                    }
                }
                return 0;
            }
            if (place == overlay_place::player && model.phone_mode && hit(lparam) == element::none)
            {
                // the empty part of the top bar drags the video window
                POINT cursor{};
                GetCursorPos(&cursor);
                ReleaseCapture(); // the move loop takes the mouse only when nothing holds it
                SendMessageW(owner, WM_NCLBUTTONDOWN, HTCAPTION,
                             MAKELPARAM(cursor.x, cursor.y));
                return 0;
            }
            pressed = hit(lparam);
            SetCapture(window);
            draw();
            present();
            return 0;
        case WM_LBUTTONUP:
        {
            ReleaseCapture();
            element const released = hit(lparam);
            element const was_pressed = std::exchange(pressed, element::none);
            draw();
            present();
            if (released == was_pressed)
            {
                run(released);
            }
            return 0;
        }
        case WM_RBUTTONUP:
            run(element::more);
            return 0;
        case WM_TIMER:
            if (wparam == idle_timer_id)
            {
                KillTimer(window, idle_timer_id);
                if (place == overlay_place::top_bar)
                {
                    // Never hide while dragging, pressing a control, or while
                    // the pointer rests anywhere on the shell or hover border.
                    if (dragging || pressed != element::none || pointer_on_hover_zone())
                    {
                        SetTimer(window, idle_timer_id, top_bar_watch_ms, nullptr);
                    }
                    else
                    {
                        begin_fade_out();
                    }
                    return 0;
                }
                if (pointer_inside || pressed != element::none)
                {
                    SetTimer(window, idle_timer_id, idle_hide_ms, nullptr);
                }
                else
                {
                    begin_fade_out();
                }
                return 0;
            }
            if (wparam == fade_timer_id)
            {
                if (place == overlay_place::top_bar)
                {
                    ULONGLONG const now = GetTickCount64();
                    float const dt = static_cast<float>(std::clamp<ULONGLONG>(now - fade_last_tick, 1ULL, 50ULL));
                    fade_last_tick = now;
                    if (fading_out)
                    {
                        fade_progress = std::max(0.0F, fade_progress - dt / top_bar_fade_out_ms);
                        if (fade_progress <= 0.0F)
                        {
                            hide_now();
                            return 0;
                        }
                    }
                    else
                    {
                        fade_progress = std::min(1.0F, fade_progress + dt / top_bar_fade_in_ms);
                        if (fade_progress >= 1.0F)
                        {
                            KillTimer(window, fade_timer_id);
                            fade_timer_running = false;
                        }
                    }
                    apply_top_bar_alpha();
                    return 0;
                }
                if (fading_out)
                {
                    alpha -= fade_out_step;
                    if (alpha <= 0)
                    {
                        hide_now();
                        return 0;
                    }
                }
                else
                {
                    alpha = std::min(255, alpha + fade_in_step);
                    if (alpha == 255)
                    {
                        KillTimer(window, fade_timer_id);
                    }
                }
                present();
                return 0;
            }
            if (wparam == notice_hold_timer_id)
            {
                KillTimer(window, notice_hold_timer_id);
                SetTimer(window, notice_fade_timer_id, fade_tick_ms, nullptr);
                return 0;
            }
            if (wparam == notice_fade_timer_id)
            {
                notice_alpha -= fade_out_step;
                if (notice_alpha <= 0)
                {
                    hide_notice();
                }
                else
                {
                    place_notice();
                }
                return 0;
            }
            break;
        default:
            break;
        }
        return DefWindowProcW(window, message, wparam, lparam);
    }

    // ---- the notice ------------------------------------------------------------

    void video_overlay::state::release_notice_surface()
    {
        if (notice_dc != nullptr && notice_previous_bitmap != nullptr)
        {
            SelectObject(notice_dc, notice_previous_bitmap);
        }
        if (notice_bitmap != nullptr)
        {
            DeleteObject(notice_bitmap);
        }
        if (notice_dc != nullptr)
        {
            DeleteDC(notice_dc);
        }
        notice_dc = nullptr;
        notice_bitmap = nullptr;
        notice_previous_bitmap = nullptr;
        notice_pixel_width = 0;
        notice_pixel_height = 0;
    }

    void video_overlay::state::hide_notice()
    {
        KillTimer(window, notice_hold_timer_id);
        KillTimer(window, notice_fade_timer_id);
        if (notice_shown && notice_window != nullptr)
        {
            ShowWindow(notice_window, SW_HIDE);
        }
        notice_shown = false;
        notice_alpha = 0;
        release_notice_surface(); // drawn anew for the next text
    }

    // Puts the notice where it belongs on the owner (top, centred) with its
    // present opacity.
    void video_overlay::state::place_notice()
    {
        if (!notice_shown || notice_window == nullptr || notice_dc == nullptr)
        {
            return;
        }
        if (!IsWindowVisible(owner) || IsIconic(owner) != FALSE)
        {
            hide_notice();
            return;
        }
        RECT client{};
        GetClientRect(owner, &client);
        POINT origin{0, 0};
        ClientToScreen(owner, &origin);
        float const scale = static_cast<float>(GetDpiForWindow(owner)) / 96.0F;
        POINT notice_place{origin.x + (static_cast<int>(client.right) - notice_pixel_width) / 2,
                           origin.y + static_cast<int>(std::lround(notice_top_margin * scale))};
        BLENDFUNCTION blend{};
        blend.BlendOp = AC_SRC_OVER;
        blend.SourceConstantAlpha = static_cast<BYTE>(std::clamp(notice_alpha, 0, 255));
        blend.AlphaFormat = AC_SRC_ALPHA;
        POINT source{0, 0};
        SIZE size{notice_pixel_width, notice_pixel_height};
        UpdateLayeredWindow(notice_window, nullptr, &notice_place, &size, notice_dc, &source, 0, &blend, ULW_ALPHA);
    }

    void video_overlay::state::show_notice(std::wstring_view text)
    {
        if (text.empty() || target == nullptr || !IsWindowVisible(owner) || IsIconic(owner) != FALSE)
        {
            return;
        }
        if (notice_window == nullptr)
        {
            // lets the mouse through: what is under it keeps getting the clicks
            notice_window = CreateWindowExW(WS_EX_LAYERED | WS_EX_TRANSPARENT | WS_EX_NOACTIVATE | WS_EX_TOOLWINDOW,
                                            overlay_class_name, L"", WS_POPUP, 0, 0, 1, 1, owner, nullptr,
                                            GetModuleHandleW(nullptr), this);
            if (notice_window == nullptr)
            {
                log::warning("notice: {}", make_win32_failure("CreateWindowExW(notice)", GetLastError()).describe());
                return;
            }
        }
        hide_notice();
        float const notice_dpi = static_cast<float>(GetDpiForWindow(owner));
        float const scale = notice_dpi / 96.0F;
        RECT client{};
        GetClientRect(owner, &client);
        float const widest = std::max(static_cast<float>(client.right) / scale - 2.0F * side_margin, 80.0F);
        float const width = std::min(text_width(text, label_format.Get()) + 2.0F * notice_padding, widest);
        int const pixel_w = std::max(static_cast<int>(std::ceil(width * scale)), 1);
        int const pixel_h = std::max(static_cast<int>(std::ceil(notice_height * scale)), 1);
        BITMAPINFO info{};
        info.bmiHeader.biSize = sizeof(info.bmiHeader);
        info.bmiHeader.biWidth = pixel_w;
        info.bmiHeader.biHeight = -pixel_h; // top-down
        info.bmiHeader.biPlanes = 1;
        info.bmiHeader.biBitCount = 32;
        info.bmiHeader.biCompression = BI_RGB;
        notice_dc = CreateCompatibleDC(nullptr);
        void *bits = nullptr;
        notice_bitmap =
            notice_dc != nullptr ? CreateDIBSection(notice_dc, &info, DIB_RGB_COLORS, &bits, nullptr, 0) : nullptr;
        if (notice_bitmap == nullptr)
        {
            log::warning("notice: {}", make_win32_failure("CreateDIBSection", GetLastError()).describe());
            release_notice_surface();
            return;
        }
        notice_previous_bitmap = SelectObject(notice_dc, notice_bitmap);
        notice_pixel_width = pixel_w;
        notice_pixel_height = pixel_h;

        RECT const bounds{0, 0, pixel_w, pixel_h};
        if (FAILED(target->BindDC(notice_dc, &bounds)))
        {
            release_notice_surface();
            return;
        }
        target->SetDpi(notice_dpi, notice_dpi);
        target->BeginDraw();
        target->Clear(rgba(0.0F, 0.0F, 0.0F, 0.0F));
        D2D1_RECT_F const pill{0.0F, 0.0F, width, notice_height};
        brush->SetColor(rgba(0.07F, 0.07F, 0.07F, 0.86F));
        target->FillRoundedRectangle(rounded(pill, notice_height / 2.0F), brush.Get());
        draw_text(text, label_format.Get(),
                  D2D1_RECT_F{notice_padding / 2.0F, 0.0F, width - notice_padding / 2.0F, notice_height}, white(0.96F),
                  DWRITE_TEXT_ALIGNMENT_CENTER);
        if (target->EndDraw() == D2DERR_RECREATE_TARGET)
        {
            if (status const recreated = create_target(); !recreated)
            {
                log::warning("notice: {}", recreated.error().describe());
            }
            release_notice_surface();
            return;
        }
        notice_shown = true;
        notice_alpha = 255;
        place_notice();
        ShowWindow(notice_window, SW_SHOWNOACTIVATE);
        SetTimer(window, notice_hold_timer_id, notice_hold_ms, nullptr);
    }

    LRESULT CALLBACK video_overlay::state::procedure(HWND handle_window, UINT message, WPARAM wparam, LPARAM lparam)
    {
        if (message == WM_NCCREATE)
        {
            auto const *creation = reinterpret_cast<CREATESTRUCTW const *>(lparam);
            SetWindowLongPtrW(handle_window, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(creation->lpCreateParams));
        }
        auto *owner_state = reinterpret_cast<state *>(GetWindowLongPtrW(handle_window, GWLP_USERDATA));
        // (the notice is a window of this class too: it only shows, and its
        // timers run on the bar's window)
        if (owner_state == nullptr || owner_state->window == nullptr || handle_window != owner_state->window)
        {
            return DefWindowProcW(handle_window, message, wparam, lparam);
        }
        return owner_state->handle(message, wparam, lparam);
    }

    video_overlay::video_overlay(std::unique_ptr<state> created_state)
        : impl{std::move(created_state)}
    {
    }

    video_overlay::~video_overlay() = default;

    outcome<std::unique_ptr<video_overlay>> video_overlay::create(void *owner_window,
                                                                  std::function<void(overlay_command command)> on_command,
                                                                  overlay_place place)
    {
        auto created = std::make_unique<state>();
        created->owner = static_cast<HWND>(owner_window);
        created->place = place;
        created->on_command = std::move(on_command);
        if (status const resources = created->create_resources(); !resources)
        {
            return std::unexpected(resources.error());
        }

        static std::once_flag registered;
        std::call_once(registered, []
        {
            WNDCLASSEXW window_class{};
            window_class.cbSize = sizeof(window_class);
            window_class.lpfnWndProc = state::procedure;
            window_class.hInstance = GetModuleHandleW(nullptr);
            window_class.hCursor = LoadCursorW(nullptr, IDC_ARROW);
            window_class.lpszClassName = overlay_class_name;
            RegisterClassExW(&window_class);
        });
        state *const shared = created.get();
        // top_bar is an unowned popup with WS_EX_LAYERED (LWA_ALPHA only, never
        // UpdateLayeredWindow) and Windows 11 Acrylic frosted glass so it sits
        // directly behind the rounded iPhone window and fades smoothly in/out.
        DWORD const ex_style = WS_EX_LAYERED | WS_EX_NOACTIVATE | WS_EX_TOOLWINDOW;
        HWND const parent_owner = place == overlay_place::top_bar ? nullptr : created->owner;
        HWND const window = CreateWindowExW(ex_style, overlay_class_name, L"", WS_POPUP, 0, 0, 1, 1, parent_owner,
                                            nullptr, GetModuleHandleW(nullptr), shared);
        if (window == nullptr)
        {
            return std::unexpected(make_win32_failure("CreateWindowExW(control bar)", GetLastError()));
        }
        created->window = window;
        if (place == overlay_place::top_bar)
        {
            SetLayeredWindowAttributes(window, 0, 0, LWA_ALPHA);
            apply_frosted_backdrop(window);
        }
        else
        {
            DWORD const round_corners = 2; // DWMWCP_ROUND
            constexpr DWORD window_corner_preference = 33; // DWMWA_WINDOW_CORNER_PREFERENCE
            DwmSetWindowAttribute(window, window_corner_preference, &round_corners, sizeof(round_corners));
        }
        return std::unique_ptr<video_overlay>{new video_overlay{std::move(created)}};
    }

    void video_overlay::set_model(overlay_model model)
    {
        if (model == impl->model)
        {
            return;
        }
        impl->model = std::move(model);
        if (impl->place != overlay_place::player)
        {
            impl->update_persistent();
        }
        if (impl->shown)
        {
            impl->draw();
            impl->present();
        }
    }

    void video_overlay::activity()
    {
        impl->show();
    }

    void video_overlay::pointer_left()
    {
        impl->pointer_left();
    }

    void video_overlay::dismiss()
    {
        if (impl->place != overlay_place::player && !impl->dragging)
        {
            impl->begin_fade_out();
        }
    }

    void video_overlay::set_dragging(bool active)
    {
        if (impl->place == overlay_place::player)
        {
            return;
        }
        impl->dragging = active;
        if (active && impl->shown && impl->fading_out)
        {
            impl->show();
        }
    }

    bool video_overlay::is_visible() const
    {
        return impl->shown;
    }

    void video_overlay::owner_changed()
    {
        if (impl->place != overlay_place::player)
        {
            impl->update_persistent();
        }
        else
        {
            if (impl->shown)
            {
                impl->follow_owner();
            }
            if (!IsWindowVisible(impl->owner) || IsIconic(impl->owner) != FALSE)
            {
                impl->hide_now();
            }
        }
        impl->place_notice(); // follows the owner, or goes with it
    }

    void video_overlay::hide()
    {
        impl->hide_now();
        if (impl->place == overlay_place::player)
        {
            impl->hide_notice();
        }
    }

    void video_overlay::notice(std::wstring text)
    {
        impl->show_notice(text);
    }

    // ---- the standby (waiting-for-connection) screen ---------------------------

    namespace
    {
        constexpr wchar_t standby_class_name[] = L"uxplay_standby_overlay";
    }

    struct standby_overlay::state
    {
        HWND owner = nullptr;
        HWND window = nullptr;
        standby_model model;

        ComPtr<ID2D1Factory> d2d_factory;
        ComPtr<IDWriteFactory> dwrite_factory;
        ComPtr<ID2D1DCRenderTarget> target;
        ComPtr<ID2D1SolidColorBrush> brush;

        HDC memory_dc = nullptr;
        HBITMAP bitmap = nullptr;
        HGDIOBJ previous_bitmap = nullptr;
        int pixel_width = 0;
        int pixel_height = 0;
        float dpi = 96.0F;
        float drawn_dpi = 0.0F;
        POINT position{};
        bool shown = false;
        D2D1_RECT_F button_rect{};
        bool has_button = false;

        ~state();

        status create_resources();
        status create_target();
        void ensure_surface(int width, int height);
        void release_surface();
        void draw();
        void present();
        void follow_owner();
        void show();
        void hide();
    };

    standby_overlay::state::~state()
    {
        if (window != nullptr)
        {
            DestroyWindow(window);
        }
        release_surface();
    }

    status standby_overlay::state::create_resources()
    {
        if (HRESULT const result = D2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED, __uuidof(ID2D1Factory), nullptr,
                                                     reinterpret_cast<void **>(d2d_factory.GetAddressOf()));
            FAILED(result))
        {
            return std::unexpected(make_hresult_failure("D2D1CreateFactory(standby)", result));
        }
        if (HRESULT const result = DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory),
                                                       reinterpret_cast<IUnknown **>(dwrite_factory.GetAddressOf()));
            FAILED(result))
        {
            return std::unexpected(make_hresult_failure("DWriteCreateFactory(standby)", result));
        }
        return create_target();
    }

    status standby_overlay::state::create_target()
    {
        target.Reset();
        brush.Reset();
        D2D1_RENDER_TARGET_PROPERTIES properties{};
        properties.type = D2D1_RENDER_TARGET_TYPE_SOFTWARE;
        properties.pixelFormat = D2D1_PIXEL_FORMAT{DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED};
        properties.usage = D2D1_RENDER_TARGET_USAGE_NONE;
        properties.minLevel = D2D1_FEATURE_LEVEL_DEFAULT;
        if (HRESULT const result = d2d_factory->CreateDCRenderTarget(&properties, target.GetAddressOf()); FAILED(result))
        {
            return std::unexpected(make_hresult_failure("CreateDCRenderTarget(standby)", result));
        }
        target->SetTextAntialiasMode(D2D1_TEXT_ANTIALIAS_MODE_GRAYSCALE);
        if (HRESULT const result = target->CreateSolidColorBrush(white(1.0F), brush.GetAddressOf()); FAILED(result))
        {
            return std::unexpected(make_hresult_failure("CreateSolidColorBrush(standby)", result));
        }
        return {};
    }

    void standby_overlay::state::ensure_surface(int width, int height)
    {
        if (width == pixel_width && height == pixel_height && memory_dc != nullptr)
        {
            return;
        }
        release_surface();
        BITMAPINFO info{};
        info.bmiHeader.biSize = sizeof(info.bmiHeader);
        info.bmiHeader.biWidth = width;
        info.bmiHeader.biHeight = -height;
        info.bmiHeader.biPlanes = 1;
        info.bmiHeader.biBitCount = 32;
        info.bmiHeader.biCompression = BI_RGB;
        memory_dc = CreateCompatibleDC(nullptr);
        void *bits = nullptr;
        bitmap = memory_dc != nullptr ? CreateDIBSection(memory_dc, &info, DIB_RGB_COLORS, &bits, nullptr, 0) : nullptr;
        if (bitmap == nullptr)
        {
            log::warning("standby screen: {}", make_win32_failure("CreateDIBSection", GetLastError()).describe());
            release_surface();
            return;
        }
        previous_bitmap = SelectObject(memory_dc, bitmap);
        pixel_width = width;
        pixel_height = height;
        drawn_dpi = 0.0F;
    }

    void standby_overlay::state::release_surface()
    {
        if (memory_dc != nullptr && previous_bitmap != nullptr)
        {
            SelectObject(memory_dc, previous_bitmap);
        }
        if (bitmap != nullptr)
        {
            DeleteObject(bitmap);
        }
        if (memory_dc != nullptr)
        {
            DeleteDC(memory_dc);
        }
        memory_dc = nullptr;
        bitmap = nullptr;
        previous_bitmap = nullptr;
        pixel_width = 0;
        pixel_height = 0;
    }

    void standby_overlay::state::draw()
    {
        if (memory_dc == nullptr || target == nullptr)
        {
            return;
        }
        RECT const bounds{0, 0, pixel_width, pixel_height};
        if (FAILED(target->BindDC(memory_dc, &bounds)))
        {
            return;
        }
        target->SetDpi(dpi, dpi);
        float const px = 96.0F / dpi;
        float const width = static_cast<float>(pixel_width) * px;
        float const height = static_cast<float>(pixel_height) * px;
        bool const zoomed = IsZoomed(owner) != FALSE;
        float const corner_r = (!zoomed && model.corner_ratio > 0.0)
                                   ? std::min(width, height) * static_cast<float>(model.corner_ratio)
                                   : 0.0F;
        button_rect = {};
        has_button = false;

        target->BeginDraw();
        target->Clear(rgba(0.0F, 0.0F, 0.0F, 0.0F));

        D2D1_RECT_F const full_rect{0.0F, 0.0F, width, height};
        D2D1_ROUNDED_RECT const phone_shape = rounded(full_rect, corner_r);

        // Clip all background fills cleanly to the exact anti-aliased phone contour
        ComPtr<ID2D1RoundedRectangleGeometry> clip_geometry;
        ComPtr<ID2D1Layer> clip_layer;
        bool clipped = false;
        if (SUCCEEDED(d2d_factory->CreateRoundedRectangleGeometry(phone_shape, clip_geometry.GetAddressOf())) &&
            SUCCEEDED(target->CreateLayer(clip_layer.GetAddressOf())))
        {
            D2D1_LAYER_PARAMETERS layer_params{};
            layer_params.contentBounds = full_rect;
            layer_params.geometricMask = clip_geometry.Get();
            layer_params.maskAntialiasMode = D2D1_ANTIALIAS_MODE_PER_PRIMITIVE;
            layer_params.maskTransform._11 = 1.0F;
            layer_params.maskTransform._22 = 1.0F;
            layer_params.opacity = 1.0F;
            layer_params.layerOptions = D2D1_LAYER_OPTIONS_NONE;
            target->PushLayer(&layer_params, clip_layer.Get());
            clipped = true;
        }

        // Translucent deep frosted glass backdrop (macOS iPhone Mirroring style)
        {
            std::array const stops{D2D1_GRADIENT_STOP{0.0F, rgba(0.11F, 0.17F, 0.27F, 0.78F)},
                                   D2D1_GRADIENT_STOP{0.48F, rgba(0.09F, 0.12F, 0.25F, 0.84F)},
                                   D2D1_GRADIENT_STOP{1.0F, rgba(0.08F, 0.09F, 0.22F, 0.88F)}};
            ComPtr<ID2D1GradientStopCollection> collection;
            ComPtr<ID2D1LinearGradientBrush> gradient;
            if (SUCCEEDED(target->CreateGradientStopCollection(stops.data(), static_cast<UINT32>(stops.size()),
                                                               collection.GetAddressOf())) &&
                SUCCEEDED(target->CreateLinearGradientBrush(
                    D2D1_LINEAR_GRADIENT_BRUSH_PROPERTIES{D2D1_POINT_2F{0.0F, 0.0F}, D2D1_POINT_2F{0.0F, height}},
                    collection.Get(), gradient.GetAddressOf())))
            {
                target->FillRectangle(full_rect, gradient.Get());
            }
            else
            {
                brush->SetColor(rgba(0.09F, 0.12F, 0.24F, 0.84F));
                target->FillRoundedRectangle(phone_shape, brush.Get());
            }
        }
        // Subtle ambient center glow for glass depth
        {
            std::array const glow_stops{D2D1_GRADIENT_STOP{0.0F, rgba(0.32F, 0.50F, 0.78F, 0.20F)},
                                        D2D1_GRADIENT_STOP{1.0F, rgba(0.10F, 0.15F, 0.30F, 0.0F)}};
            ComPtr<ID2D1GradientStopCollection> collection;
            ComPtr<ID2D1RadialGradientBrush> radial;
            float const glow_r = std::max(width, height) * 0.55F;
            if (SUCCEEDED(target->CreateGradientStopCollection(glow_stops.data(), static_cast<UINT32>(glow_stops.size()),
                                                               collection.GetAddressOf())) &&
                SUCCEEDED(target->CreateRadialGradientBrush(
                    D2D1_RADIAL_GRADIENT_BRUSH_PROPERTIES{D2D1_POINT_2F{width * 0.5F, height * 0.44F},
                                                          D2D1_POINT_2F{0.0F, 0.0F}, glow_r, glow_r},
                    collection.Get(), radial.GetAddressOf())))
            {
                target->FillRectangle(full_rect, radial.Get());
            }
        }

        if (clipped)
        {
            target->PopLayer();
        }

        // Delicate inner glass highlight + subtle dark rim around the phone shape
        if (corner_r > 0.0F)
        {
            D2D1_RECT_F const inner_rect{1.5F * px, 1.5F * px, width - 1.5F * px, height - 1.5F * px};
            brush->SetColor(white(0.14F));
            target->DrawRoundedRectangle(rounded(inner_rect, std::max(corner_r - 1.5F * px, 0.0F)), brush.Get(), px);
            D2D1_RECT_F const rim_rect{0.5F * px, 0.5F * px, width - 0.5F * px, height - 0.5F * px};
            brush->SetColor(rgba(0.0F, 0.0F, 0.0F, 0.34F));
            target->DrawRoundedRectangle(rounded(rim_rect, std::max(corner_r - 0.5F * px, 0.0F)), brush.Get(), px);
        }

        // Responsive scale for the centered icon + text + button stack
        float const s = std::clamp(width / 340.0F, 0.65F, 1.15F);
        float const icon_w = 46.0F * s;
        float const icon_h = 92.0F * s;
        float const text_max_w = std::max(width - 48.0F * s, 80.0F);
        float const gap_after_icon = 18.0F * s;
        float const gap_after_title = 8.0F * s;
        float const gap_after_subtitle = 22.0F * s;

        ComPtr<IDWriteTextFormat> title_format;
        ComPtr<IDWriteTextFormat> subtitle_format;
        ComPtr<IDWriteTextFormat> btn_format;
        dwrite_factory->CreateTextFormat(L"Segoe UI", nullptr, DWRITE_FONT_WEIGHT_SEMI_BOLD, DWRITE_FONT_STYLE_NORMAL,
                                         DWRITE_FONT_STRETCH_NORMAL, 17.5F * s, ui_locale_name().data(),
                                         title_format.GetAddressOf());
        dwrite_factory->CreateTextFormat(L"Segoe UI", nullptr, DWRITE_FONT_WEIGHT_NORMAL, DWRITE_FONT_STYLE_NORMAL,
                                         DWRITE_FONT_STRETCH_NORMAL, 12.5F * s, ui_locale_name().data(),
                                         subtitle_format.GetAddressOf());
        dwrite_factory->CreateTextFormat(L"Segoe UI", nullptr, DWRITE_FONT_WEIGHT_SEMI_BOLD, DWRITE_FONT_STYLE_NORMAL,
                                         DWRITE_FONT_STRETCH_NORMAL, 12.5F * s, ui_locale_name().data(),
                                         btn_format.GetAddressOf());
        if (title_format)
        {
            title_format->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_CENTER);
            title_format->SetWordWrapping(DWRITE_WORD_WRAPPING_WRAP);
        }
        if (subtitle_format)
        {
            subtitle_format->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_CENTER);
            subtitle_format->SetWordWrapping(DWRITE_WORD_WRAPPING_WRAP);
        }
        if (btn_format)
        {
            btn_format->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_CENTER);
            btn_format->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
            btn_format->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
        }

        ComPtr<IDWriteTextLayout> title_layout;
        float title_h = 0.0F;
        if (title_format && !model.title.empty() &&
            SUCCEEDED(dwrite_factory->CreateTextLayout(model.title.data(), static_cast<UINT32>(model.title.size()),
                                                       title_format.Get(), text_max_w, 200.0F,
                                                       title_layout.GetAddressOf())))
        {
            DWRITE_TEXT_METRICS m{};
            title_layout->GetMetrics(&m);
            title_h = std::ceil(m.height);
        }

        ComPtr<IDWriteTextLayout> subtitle_layout;
        float subtitle_h = 0.0F;
        if (subtitle_format && !model.subtitle.empty() &&
            SUCCEEDED(dwrite_factory->CreateTextLayout(model.subtitle.data(),
                                                       static_cast<UINT32>(model.subtitle.size()),
                                                       subtitle_format.Get(), text_max_w, 240.0F,
                                                       subtitle_layout.GetAddressOf())))
        {
            DWRITE_TEXT_METRICS m{};
            subtitle_layout->GetMetrics(&m);
            subtitle_h = std::ceil(m.height);
        }

        float btn_w = 0.0F;
        float const btn_h = !model.action_label.empty() ? 31.0F * s : 0.0F;
        if (btn_format && !model.action_label.empty())
        {
            ComPtr<IDWriteTextLayout> btn_layout;
            if (SUCCEEDED(dwrite_factory->CreateTextLayout(model.action_label.data(),
                                                           static_cast<UINT32>(model.action_label.size()),
                                                           btn_format.Get(), text_max_w, btn_h,
                                                           btn_layout.GetAddressOf())))
            {
                DWRITE_TEXT_METRICS m{};
                btn_layout->GetMetrics(&m);
                btn_w = std::clamp(std::ceil(m.widthIncludingTrailingWhitespace) + 38.0F * s, 96.0F * s, text_max_w);
            }
        }

        float total_h = icon_h;
        if (title_h > 0.0F)
        {
            total_h += gap_after_icon + title_h;
        }
        if (subtitle_h > 0.0F)
        {
            total_h += gap_after_title + subtitle_h;
        }
        if (btn_h > 0.0F && btn_w > 0.0F)
        {
            total_h += gap_after_subtitle + btn_h;
        }

        float y = std::max(24.0F * s, (height - total_h) * 0.48F);

        // 1. iPhone silhouette icon with soft shadow, silver screen & Dynamic Island
        {
            float const ix = (width - icon_w) * 0.5F;
            D2D1_RECT_F const body{ix, y, ix + icon_w, y + icon_h};
            D2D1_RECT_F const shadow{ix, y + 3.0F * s, ix + icon_w, y + icon_h + 3.0F * s};
            float const body_r = 10.0F * s;
            brush->SetColor(rgba(0.0F, 0.0F, 0.0F, 0.28F));
            target->FillRoundedRectangle(rounded(shadow, body_r), brush.Get());

            brush->SetColor(rgba(0.07F, 0.08F, 0.10F, 0.96F));
            target->FillRoundedRectangle(rounded(body, body_r), brush.Get());

            float const bezel = 2.6F * s;
            D2D1_RECT_F const screen{body.left + bezel, body.top + bezel, body.right - bezel, body.bottom - bezel};
            float const screen_r = std::max(body_r - bezel, 2.0F);
            std::array const screen_stops{D2D1_GRADIENT_STOP{0.0F, rgba(0.70F, 0.72F, 0.75F, 0.96F)},
                                          D2D1_GRADIENT_STOP{1.0F, rgba(0.55F, 0.57F, 0.61F, 0.96F)}};
            ComPtr<ID2D1GradientStopCollection> collection;
            ComPtr<ID2D1LinearGradientBrush> screen_grad;
            if (SUCCEEDED(target->CreateGradientStopCollection(screen_stops.data(),
                                                               static_cast<UINT32>(screen_stops.size()),
                                                               collection.GetAddressOf())) &&
                SUCCEEDED(target->CreateLinearGradientBrush(
                    D2D1_LINEAR_GRADIENT_BRUSH_PROPERTIES{D2D1_POINT_2F{0.0F, screen.top},
                                                          D2D1_POINT_2F{0.0F, screen.bottom}},
                    collection.Get(), screen_grad.GetAddressOf())))
            {
                target->FillRoundedRectangle(rounded(screen, screen_r), screen_grad.Get());
            }
            else
            {
                brush->SetColor(rgba(0.62F, 0.64F, 0.68F, 0.96F));
                target->FillRoundedRectangle(rounded(screen, screen_r), brush.Get());
            }

            // Dynamic Island pill at top-center of screen
            float const island_w = 13.0F * s;
            float const island_h = 3.4F * s;
            D2D1_RECT_F const island{(width - island_w) * 0.5F, screen.top + 3.2F * s, (width + island_w) * 0.5F,
                                     screen.top + 3.2F * s + island_h};
            brush->SetColor(rgba(0.05F, 0.05F, 0.07F, 0.96F));
            target->FillRoundedRectangle(rounded(island, island_h * 0.5F), brush.Get());

            // Subtle specular rim around the phone icon body
            brush->SetColor(white(0.18F));
            target->DrawRoundedRectangle(rounded(body, body_r), brush.Get(), 0.9F * s);
            y += icon_h;
        }

        // 2. Bold centered title
        if (title_layout)
        {
            y += gap_after_icon;
            brush->SetColor(white(0.96F));
            target->DrawTextLayout(D2D1_POINT_2F{(width - text_max_w) * 0.5F, y}, title_layout.Get(), brush.Get());
            y += title_h;
        }

        // 3. Soft centered subtitle
        if (subtitle_layout)
        {
            y += gap_after_title;
            brush->SetColor(white(0.76F));
            target->DrawTextLayout(D2D1_POINT_2F{(width - text_max_w) * 0.5F, y}, subtitle_layout.Get(), brush.Get());
            y += subtitle_h;
        }

        // 4. Translucent frosted action pill button
        if (btn_format && btn_w > 0.0F && btn_h > 0.0F)
        {
            y += gap_after_subtitle;
            D2D1_RECT_F const pill{(width - btn_w) * 0.5F, y, (width + btn_w) * 0.5F, y + btn_h};
            float const pill_r = 8.0F * s;
            float const fill_a = model.button_pressed ? 0.30F : (model.button_hovered ? 0.23F : 0.15F);
            brush->SetColor(white(fill_a));
            target->FillRoundedRectangle(rounded(pill, pill_r), brush.Get());
            brush->SetColor(white(0.20F));
            target->DrawRoundedRectangle(rounded(pill, pill_r), brush.Get(), px);
            brush->SetColor(white(0.94F));
            target->DrawText(model.action_label.data(), static_cast<UINT32>(model.action_label.size()),
                             btn_format.Get(), pill, brush.Get(), D2D1_DRAW_TEXT_OPTIONS_CLIP);
            button_rect = pill;
            has_button = true;
        }

        HRESULT const result = target->EndDraw();
        if (result == D2DERR_RECREATE_TARGET)
        {
            if (status const recreated = create_target(); !recreated)
            {
                log::warning("standby screen: {}", recreated.error().describe());
            }
        }
        drawn_dpi = dpi;
    }

    void standby_overlay::state::present()
    {
        if (memory_dc == nullptr || window == nullptr)
        {
            return;
        }
        BLENDFUNCTION blend{};
        blend.BlendOp = AC_SRC_OVER;
        blend.SourceConstantAlpha = 255;
        blend.AlphaFormat = AC_SRC_ALPHA;
        POINT source{0, 0};
        SIZE size{pixel_width, pixel_height};
        UpdateLayeredWindow(window, nullptr, &position, &size, memory_dc, &source, 0, &blend, ULW_ALPHA);
    }

    void standby_overlay::state::follow_owner()
    {
        if (!shown)
        {
            return;
        }
        if (!IsWindowVisible(owner) || IsIconic(owner) != FALSE)
        {
            if (IsWindowVisible(window) != FALSE)
            {
                ShowWindow(window, SW_HIDE);
            }
            return;
        }
        RECT client{};
        GetClientRect(owner, &client);
        POINT origin{0, 0};
        ClientToScreen(owner, &origin);
        int const width = static_cast<int>(client.right);
        int const height = static_cast<int>(client.bottom);
        if (width <= 0 || height <= 0)
        {
            return;
        }
        dpi = static_cast<float>(GetDpiForWindow(owner));
        POINT const before = position;
        int const before_w = pixel_width;
        int const before_h = pixel_height;
        position = origin;
        ensure_surface(width, height);
        bool const need_draw = drawn_dpi != dpi || before_w != pixel_width || before_h != pixel_height;
        if (need_draw)
        {
            draw();
            present();
            if (IsWindowVisible(window) == FALSE)
            {
                ShowWindow(window, SW_SHOWNOACTIVATE);
            }
        }
        else if (IsWindowVisible(window) == FALSE)
        {
            present();
            ShowWindow(window, SW_SHOWNOACTIVATE);
        }
        else if (before.x != position.x || before.y != position.y)
        {
            SetWindowPos(window, nullptr, position.x, position.y, 0, 0,
                         SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE | SWP_NOOWNERZORDER);
        }
    }

    void standby_overlay::state::show()
    {
        shown = true;
        follow_owner();
    }

    void standby_overlay::state::hide()
    {
        shown = false;
        if (window != nullptr && IsWindowVisible(window) != FALSE)
        {
            ShowWindow(window, SW_HIDE);
        }
    }

    standby_overlay::standby_overlay(std::unique_ptr<state> created_state)
        : impl{std::move(created_state)}
    {
    }

    standby_overlay::~standby_overlay() = default;

    outcome<std::unique_ptr<standby_overlay>> standby_overlay::create(void *owner_window)
    {
        auto created = std::make_unique<state>();
        created->owner = static_cast<HWND>(owner_window);
        if (status const resources = created->create_resources(); !resources)
        {
            return std::unexpected(resources.error());
        }
        static std::once_flag registered;
        std::call_once(registered, []
        {
            WNDCLASSEXW window_class{};
            window_class.cbSize = sizeof(window_class);
            window_class.lpfnWndProc = DefWindowProcW;
            window_class.hInstance = GetModuleHandleW(nullptr);
            window_class.lpszClassName = standby_class_name;
            RegisterClassExW(&window_class);
        });
        HWND const window =
            CreateWindowExW(WS_EX_LAYERED | WS_EX_TRANSPARENT | WS_EX_NOACTIVATE | WS_EX_TOOLWINDOW, standby_class_name,
                            L"", WS_POPUP, 0, 0, 1, 1, created->owner, nullptr, GetModuleHandleW(nullptr), nullptr);
        if (window == nullptr)
        {
            return std::unexpected(make_win32_failure("CreateWindowExW(standby)", GetLastError()));
        }
        created->window = window;
        return std::unique_ptr<standby_overlay>{new standby_overlay{std::move(created)}};
    }

    void standby_overlay::set_model(standby_model model)
    {
        if (model == impl->model)
        {
            return;
        }
        impl->model = std::move(model);
        impl->drawn_dpi = 0.0F;
        if (impl->shown)
        {
            impl->follow_owner();
        }
    }

    void standby_overlay::show()
    {
        impl->show();
    }

    void standby_overlay::hide()
    {
        impl->hide();
    }

    void standby_overlay::owner_changed()
    {
        impl->follow_owner();
    }

    bool standby_overlay::hit_button(int client_x, int client_y) const
    {
        if (!impl->shown || !impl->has_button || impl->dpi <= 0.0F)
        {
            return false;
        }
        float const x = static_cast<float>(client_x) * 96.0F / impl->dpi;
        float const y = static_cast<float>(client_y) * 96.0F / impl->dpi;
        return contains(impl->button_rect, x, y);
    }
}
