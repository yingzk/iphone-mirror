// SPDX-License-Identifier: MIT
// Windows clipboard reading and writing for bidirectional clipboard sharing
// with the iPhone (UTF-8 text and PNG/DIB images via WIC).
//
// Safe to call from a background worker thread (initializes COM per call and
// retries OpenClipboard briefly when another program holds the clipboard).
export module uxplay_clipboard;

import std;
import uxplay_status;

export namespace uxplay
{
    struct clipboard_item
    {
        // UTF-8 text with '\n' line endings (empty optional when none)
        std::optional<std::string> text_utf8;
        // PNG-encoded image bytes (empty when none)
        std::vector<std::uint8_t> image_png;
        // Windows GetClipboardSequenceNumber() at the time the clipboard was read
        std::uint32_t sequence_number = 0;

        [[nodiscard]] bool empty() const noexcept
        {
            return !text_utf8 && image_png.empty();
        }
    };

    // Pure line-ending conversions (unit-tested)
    [[nodiscard]] std::string normalize_newlines_to_lf(std::string_view text);
    [[nodiscard]] std::string normalize_newlines_to_crlf(std::string_view text);

    // Reads the current shareable content (UTF-8 text, or PNG image when there
    // is no text) from the Windows clipboard.  Returns an empty item when the
    // clipboard holds no shareable content or carries the Windows privacy
    // marker ("ExcludeClipboardContentFromMonitorProcessing").
    [[nodiscard]] outcome<clipboard_item> read_windows_clipboard(void *owner_window);

    // Writes UTF-8 text (converting '\n' to "\r\n") onto the Windows clipboard.
    // Returns the resulting GetClipboardSequenceNumber().
    [[nodiscard]] outcome<std::uint32_t> write_windows_clipboard_text(void *owner_window, std::string_view utf8);

    // Decodes an image (PNG, JPEG, HEIC, TIFF, GIF, WebP via WIC) and writes
    // both CF_DIB and PNG formats onto the Windows clipboard.
    // Returns the resulting GetClipboardSequenceNumber().
    [[nodiscard]] outcome<std::uint32_t> write_windows_clipboard_image(void *owner_window,
                                                                       std::span<std::uint8_t const> encoded_bytes,
                                                                       std::string_view uti);
}
