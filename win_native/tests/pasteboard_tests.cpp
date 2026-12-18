// SPDX-License-Identifier: MIT
// Unit tests for the pasteboard wire encoding/decoding (no phone needed), plus
// an opt-in --probe mode that checks service availability and PULL on a cabled
// iPhone without touching displayservice.
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <winsock2.h>

import std;
import uxplay_status;
import uxplay_remote_xpc;
import uxplay_property_list;
import uxplay_usbmux;
import uxplay_lockdown;
import uxplay_device_tunnel;
import uxplay_core_device;
import uxplay_app_service;
import uxplay_pasteboard;
import uxplay_clipboard;

namespace
{
    int failures = 0;

    void check(bool condition, std::string_view label)
    {
        if (!condition)
        {
            std::cerr << "FAIL: " << label << '\n';
            ++failures;
        }
    }

    void test_pull_request()
    {
        uxplay::xpc_value const req = uxplay::build_pasteboard_pull_request("promiseSecondary", "general");
        check(req.find("command") != nullptr && req.find("command")->as_text() == "PULL", "pull command");
        check(req.find("pasteboardName") != nullptr && req.find("pasteboardName")->as_text() == "general",
              "pull pasteboardName");
        uxplay::xpc_value const *const policy = req.find("dataPolicy");
        check(policy != nullptr && policy->find("promiseSecondary") != nullptr, "pull policy");
    }

    void test_set_text_request()
    {
        std::string_view const sample = "Hello 世界";
        uxplay::xpc_value const req = uxplay::build_pasteboard_set_text_request(sample);
        check(req.find("command") != nullptr && req.find("command")->as_text() == "SET", "set text command");
        check(req.find("sourceMetadata") != nullptr && req.find("sourceMetadata")->type == uxplay::xpc_value::kind::null,
              "set text sourceMetadata null");
        uxplay::xpc_value const *const items = req.find("items");
        check(items != nullptr && items->items.size() == 1, "set text 1 item");
        uxplay::pasteboard_snapshot const parsed = uxplay::parse_pasteboard_snapshot(req);
        check(parsed.content.text == sample, "set text roundtrip parse");
        check(parsed.content.image.empty(), "set text has no image");
    }

    void test_set_image_and_placeholder_filter()
    {
        std::array<std::uint8_t, 8> const fake_png{0x89, 0x50, 0x4E, 0x47, 0x0D, 0x0A, 0x1A, 0x0A};
        uxplay::xpc_value data_map = uxplay::xpc_value::of_dictionary();
        uxplay::xpc_value png_entry = uxplay::xpc_value::of_dictionary();
        png_entry.set("data", uxplay::xpc_value::of_data(fake_png));
        data_map.set("public.png", std::move(png_entry));

        // Plain-text stand-in containing U+FFFC + newline should be stripped when image is present.
        std::string const placeholder = "\xEF\xBF\xBC\n ";
        uxplay::xpc_value text_entry = uxplay::xpc_value::of_dictionary();
        text_entry.set("data", uxplay::xpc_value::of_data(
                                   std::span{reinterpret_cast<std::uint8_t const *>(placeholder.data()),
                                             placeholder.size()}));
        data_map.set("public.utf8-plain-text", std::move(text_entry));

        uxplay::xpc_value item = uxplay::xpc_value::of_dictionary();
        item.set("data", std::move(data_map));

        uxplay::xpc_value meta = uxplay::xpc_value::of_dictionary();
        meta.set("nonce", uxplay::xpc_value::of_text("abc-123"));
        meta.set("changeCount", uxplay::xpc_value::of_signed(42));

        uxplay::xpc_value pb = uxplay::xpc_value::of_dictionary();
        pb.set("items", uxplay::xpc_value::of_array({std::move(item)}));
        pb.set("metadata", std::move(meta));

        uxplay::xpc_value reply = uxplay::xpc_value::of_dictionary();
        reply.set("command", uxplay::xpc_value::of_text("PULL_REPLY"));
        reply.set("pasteboard", std::move(pb));

        uxplay::pasteboard_snapshot const parsed = uxplay::parse_pasteboard_snapshot(reply);
        check(parsed.change.valid && parsed.change.nonce == "abc-123" && parsed.change.change_count == 42,
              "change id parsed");
        check(!parsed.content.text.has_value(), "placeholder text stripped when image present");
        check(parsed.content.image_uti == "public.png", "image uti parsed");
        check(parsed.content.image.size() == fake_png.size(), "image bytes parsed");
    }

    void test_newline_normalization()
    {
        check(uxplay::normalize_newlines_to_lf("a\r\nb\rc\nd") == "a\nb\nc\nd", "normalize to LF");
        check(uxplay::normalize_newlines_to_crlf("a\nb\r\nc\rd") == "a\r\nb\r\nc\r\nd", "normalize to CRLF");
        check(uxplay::normalize_newlines_to_lf("") == "", "empty LF");
        check(uxplay::normalize_newlines_to_crlf("") == "", "empty CRLF");
    }

    int probe_device(bool do_roundtrip)
    {
        WSADATA wsa{};
        if (WSAStartup(MAKEWORD(2, 2), &wsa) != 0)
        {
            std::cerr << "WSAStartup failed\n";
            return 1;
        }
        auto const phone = uxplay::phone_on_cable();
        if (!phone)
        {
            std::cerr << "phone_on_cable: " << phone.error().describe() << '\n';
            WSACleanup();
            return 1;
        }
        auto const lockdown = uxplay::lockdown_session::open(*phone);
        if (!lockdown)
        {
            std::cerr << "lockdown: " << lockdown.error().describe() << '\n';
            WSACleanup();
            return 1;
        }
        auto const tunnel = uxplay::device_tunnel::open(**lockdown);
        if (!tunnel)
        {
            std::cerr << "tunnel: " << tunnel.error().describe() << '\n';
            WSACleanup();
            return 1;
        }
        auto const directory = uxplay::service_directory::open(**tunnel, (*lockdown)->host_identity());
        if (!directory)
        {
            std::cerr << "directory: " << directory.error().describe() << '\n';
            WSACleanup();
            return 1;
        }
        std::cout << "RSD services: " << (*directory)->size() << '\n';
        std::cout << "  pasteboardservice: " << ((*directory)->offers(uxplay::pasteboard_service_name) ? "YES" : "NO")
                  << '\n';
        std::cout << "  notification_proxy.remote: "
                  << ((*directory)->offers(uxplay::notification_proxy_remote_name) ? "YES" : "NO") << '\n';
        std::cout << "  notification_proxy.shim.remote: "
                  << ((*directory)->offers(uxplay::notification_proxy_shim_name) ? "YES" : "NO") << '\n';
        if (!(*directory)->offers(uxplay::pasteboard_service_name))
        {
            WSACleanup();
            return 2;
        }
        auto const pulled = uxplay::pull_pasteboard(**directory, "promiseSecondary");
        if (!pulled)
        {
            std::cerr << "pull_pasteboard: " << pulled.error().describe() << '\n';
            WSACleanup();
            return 3;
        }
        std::cout << "PULL succeeded: changeCount=" << pulled->change.change_count
                  << " valid=" << (pulled->change.valid ? "true" : "false")
                  << " text_bytes=" << (pulled->content.text ? pulled->content.text->size() : 0)
                  << " image_bytes=" << pulled->content.image.size() << " image_uti=" << pulled->content.image_uti
                  << '\n';

        if (do_roundtrip)
        {
            // Preserve the user's current text if present, test SET + PULL + pasteboard_monitor notification, then restore.
            std::optional<std::string> const original_text = pulled->content.text;
            std::string const probe_text = "MirrorDock clipboard test \xE6\xB5\x8B\xE8\xAF\x95";
            std::mutex cb_mutex;
            std::condition_variable cb_cv;
            std::optional<uxplay::pasteboard_content> observed;
            auto monitor = uxplay::pasteboard_monitor::start(
                **directory,
                [&](uxplay::pasteboard_content const &content)
                {
                    {
                        std::scoped_lock lock{cb_mutex};
                        observed = content;
                    }
                    cb_cv.notify_all();
                });
            if (!monitor)
            {
                std::cerr << "pasteboard_monitor::start: " << monitor.error().describe() << '\n';
                WSACleanup();
                return 4;
            }
            // Give watch_loop a brief moment to register ObserveNotification and capture baseline.
            std::this_thread::sleep_for(std::chrono::milliseconds{400});
            // 1) Own SET via monitor must NOT echo back to callback.
            (*monitor)->set_text(probe_text);
            std::this_thread::sleep_for(std::chrono::milliseconds{700});
            {
                std::scoped_lock lock{cb_mutex};
                if (observed.has_value())
                {
                    std::cerr << "FAIL: own monitor set_text echoed back!\n";
                    WSACleanup();
                    return 6;
                }
            }
            std::cout << "Echo suppression VERIFIED (monitor.set_text did not echo)\n";
            // 2) External SET (simulating copy on phone) MUST trigger on_change callback via notification proxy!
            std::string const phone_text = "From iPhone \xE6\x89\x8B\xE6\x9C\xBA\xE5\xA4\x8D\xE5\x88\xB6";
            auto const ext_set = uxplay::set_pasteboard_text(**directory, phone_text);
            if (!ext_set)
            {
                std::cerr << "external set_pasteboard_text: " << ext_set.error().describe() << '\n';
                WSACleanup();
                return 7;
            }
            {
                std::unique_lock lock{cb_mutex};
                cb_cv.wait_for(lock, std::chrono::seconds{5}, [&] { return observed.has_value(); });
                if (!observed || observed->text != phone_text)
                {
                    std::cerr << "FAIL: external pasteboard change was not delivered by monitor!\n";
                    WSACleanup();
                    return 8;
                }
            }
            std::cout << "Live notification + Phone->PC callback VERIFIED (" << observed->text->size() << " bytes)\n";
            monitor->reset();
            if (original_text && !original_text->empty())
            {
                static_cast<void>(uxplay::set_pasteboard_text(**directory, *original_text));
            }
        }
        WSACleanup();
        return 0;
    }
}

int main(int argc, char **argv)
{
    if (argc >= 2 && std::string_view{argv[1]} == "--probe")
    {
        bool const roundtrip = argc >= 3 && std::string_view{argv[2]} == "--roundtrip";
        return probe_device(roundtrip);
    }
    test_pull_request();
    test_set_text_request();
    test_set_image_and_placeholder_filter();
    test_newline_normalization();
    if (failures == 0)
    {
        std::cout << "pasteboard_tests: all passed\n";
    }
    return failures == 0 ? 0 : 1;
}
