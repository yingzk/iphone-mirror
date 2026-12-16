// SPDX-License-Identifier: GPL-3.0-or-later
// The text channel to the MirrorDock keyboard extension on the phone: a TCP
// port of the companion app that usbmuxd reaches over the cable.  One frame
// is a big-endian 32-bit length, one command byte and the UTF-8 text (for
// "insert"); the extension types it with textDocumentProxy.
export module uxplay_text_channel;

import std;
import uxplay_status;

export namespace uxplay
{
    // the port the keyboard extension listens on
    inline constexpr std::uint16_t text_channel_port = 47321;

    enum class text_command : std::uint8_t
    {
        insert = 1,    // the UTF-8 text after the command byte
        backspace = 2, // one character back
        enter = 3,     // a new line
    };

    // Sends one frame to the keyboard extension of the phone on the cable.
    // Fails when the extension is not listening (it is not the keyboard in use).
    [[nodiscard]] status send_text_command(text_command command, std::string_view utf8 = {});
}
