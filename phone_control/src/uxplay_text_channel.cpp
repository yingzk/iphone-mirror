// SPDX-License-Identifier: GPL-3.0-or-later
module uxplay_text_channel;

import std;
import uxplay_status;
import uxplay_usbmux;
import uxplay_byte_stream;
import uxplay_device_stream;
import uxplay_app_service;

namespace uxplay
{
    namespace
    {
        constexpr std::size_t longest_text = 64 * 1024;
    }

    status send_text_command(text_command command, std::string_view utf8)
    {
        if (utf8.size() > longest_text)
        {
            return std::unexpected(make_failure("text channel", 0, "the text is too long for one frame"));
        }
        outcome<usbmux_device> const device = phone_on_cable();
        if (!device)
        {
            return std::unexpected(device.error());
        }
        outcome<device_socket> socket = usbmux_connect(device->identifier, text_channel_port);
        if (!socket)
        {
            return std::unexpected(socket.error());
        }
        device_stream stream{std::move(*socket)};
        stream.set_read_patience(std::chrono::milliseconds{500});
        std::vector<std::uint8_t> frame;
        frame.reserve(5 + utf8.size());
        std::uint32_t const length = static_cast<std::uint32_t>(1 + utf8.size());
        frame.push_back(static_cast<std::uint8_t>(length >> 24));
        frame.push_back(static_cast<std::uint8_t>(length >> 16));
        frame.push_back(static_cast<std::uint8_t>(length >> 8));
        frame.push_back(static_cast<std::uint8_t>(length));
        frame.push_back(static_cast<std::uint8_t>(command));
        frame.insert(frame.end(), utf8.begin(), utf8.end());
        if (status const sent = stream.write_all(frame); !sent)
        {
            return sent;
        }
        // the extension answers one byte: 0 for done, anything else is an error
        std::array<std::uint8_t, 1> answer{};
        if (status const read = stream.read_exact(answer); !read)
        {
            return std::unexpected(make_failure("text channel", 0, "the keyboard extension did not answer"));
        }
        if (answer[0] != 0)
        {
            return std::unexpected(make_failure("text channel", answer[0], "the keyboard extension refused the text"));
        }
        return {};
    }
}
