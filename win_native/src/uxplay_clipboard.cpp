// SPDX-License-Identifier: MIT
module;

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <objbase.h>
#include <wincodec.h>
#include <wrl/client.h>

module uxplay_clipboard;

import std;
import uxplay_status;

namespace uxplay
{
    namespace
    {
        using Microsoft::WRL::ComPtr;

        constexpr int clipboard_attempts = 8;
        constexpr DWORD clipboard_retry_ms = 25;
        constexpr std::size_t max_text_bytes = 8 * 1024 * 1024;
        constexpr std::size_t max_image_bytes = 24 * 1024 * 1024;
        constexpr std::array<std::uint8_t, 8> png_signature{0x89, 0x50, 0x4E, 0x47, 0x0D, 0x0A, 0x1A, 0x0A};

        struct com_scope
        {
            HRESULT entered = CoInitializeEx(nullptr, COINIT_MULTITHREADED);

            com_scope() = default;
            com_scope(com_scope const &) = delete;
            com_scope &operator=(com_scope const &) = delete;

            ~com_scope()
            {
                if (SUCCEEDED(entered))
                {
                    CoUninitialize();
                }
            }
        };

        struct clipboard_guard
        {
            bool open = false;

            void close()
            {
                if (open)
                {
                    CloseClipboard();
                    open = false;
                }
            }

            ~clipboard_guard()
            {
                close();
            }
        };

        [[nodiscard]] status open_clipboard(HWND owner, clipboard_guard &guard)
        {
            DWORD problem = ERROR_SUCCESS;
            for (int attempt = 0; attempt < clipboard_attempts; ++attempt)
            {
                if (OpenClipboard(owner) != FALSE)
                {
                    guard.open = true;
                    return {};
                }
                problem = GetLastError();
                Sleep(clipboard_retry_ms);
            }
            return std::unexpected(make_win32_failure("OpenClipboard", problem));
        }

        [[nodiscard]] std::size_t padded_row(int width)
        {
            return (static_cast<std::size_t>(width) * 3 + 3) & ~std::size_t{3};
        }

        [[nodiscard]] bool has_png_signature(std::span<std::uint8_t const> bytes)
        {
            return bytes.size() >= png_signature.size() &&
                   std::equal(png_signature.begin(), png_signature.end(), bytes.begin());
        }

        [[nodiscard]] DWORD give_to_clipboard(UINT format, std::span<std::uint8_t const> bytes)
        {
            HGLOBAL const memory = GlobalAlloc(GMEM_MOVEABLE, bytes.size());
            if (memory == nullptr)
            {
                return GetLastError();
            }
            void *const place = GlobalLock(memory);
            if (place == nullptr)
            {
                DWORD const problem = GetLastError();
                GlobalFree(memory);
                return problem;
            }
            std::memcpy(place, bytes.data(), bytes.size());
            GlobalUnlock(memory);
            if (SetClipboardData(format, memory) == nullptr)
            {
                DWORD const problem = GetLastError();
                GlobalFree(memory);
                return problem;
            }
            return ERROR_SUCCESS;
        }

        [[nodiscard]] outcome<std::vector<std::uint8_t>> encode_wic_source_to_png(IWICImagingFactory &factory,
                                                                                  IWICBitmapSource &source)
        {
            UINT width = 0;
            UINT height = 0;
            if (HRESULT const hr = source.GetSize(&width, &height); FAILED(hr) || width == 0 || height == 0 ||
                                                                    width > 16384 || height > 16384)
            {
                return std::unexpected(make_hresult_failure("IWICBitmapSource::GetSize", hr));
            }
            ComPtr<IWICFormatConverter> converter;
            if (HRESULT const hr = factory.CreateFormatConverter(&converter); FAILED(hr))
            {
                return std::unexpected(make_hresult_failure("IWICImagingFactory::CreateFormatConverter", hr));
            }
            if (HRESULT const hr = converter->Initialize(&source, GUID_WICPixelFormat24bppBGR, WICBitmapDitherTypeNone,
                                                         nullptr, 0.0, WICBitmapPaletteTypeCustom);
                FAILED(hr))
            {
                return std::unexpected(make_hresult_failure("IWICFormatConverter::Initialize", hr));
            }
            ComPtr<IStream> stream;
            if (HRESULT const hr = CreateStreamOnHGlobal(nullptr, TRUE, &stream); FAILED(hr))
            {
                return std::unexpected(make_hresult_failure("CreateStreamOnHGlobal", hr));
            }
            ComPtr<IWICBitmapEncoder> encoder;
            ComPtr<IWICBitmapFrameEncode> frame;
            WICPixelFormatGUID format = GUID_WICPixelFormat24bppBGR;
            HRESULT hr = factory.CreateEncoder(GUID_ContainerFormatPng, nullptr, &encoder);
            if (SUCCEEDED(hr))
            {
                hr = encoder->Initialize(stream.Get(), WICBitmapEncoderNoCache);
            }
            if (SUCCEEDED(hr))
            {
                hr = encoder->CreateNewFrame(&frame, nullptr);
            }
            if (SUCCEEDED(hr))
            {
                hr = frame->Initialize(nullptr);
            }
            if (SUCCEEDED(hr))
            {
                hr = frame->SetSize(width, height);
            }
            if (SUCCEEDED(hr))
            {
                hr = frame->SetPixelFormat(&format);
            }
            if (SUCCEEDED(hr))
            {
                hr = frame->WriteSource(converter.Get(), nullptr);
            }
            if (SUCCEEDED(hr))
            {
                hr = frame->Commit();
            }
            if (SUCCEEDED(hr))
            {
                hr = encoder->Commit();
            }
            if (FAILED(hr))
            {
                return std::unexpected(make_hresult_failure("WIC PNG encode", hr));
            }
            STATSTG facts{};
            HGLOBAL memory = nullptr;
            if (FAILED(hr = stream->Stat(&facts, STATFLAG_NONAME)) ||
                FAILED(hr = GetHGlobalFromStream(stream.Get(), &memory)))
            {
                return std::unexpected(make_hresult_failure("WIC PNG stream", hr));
            }
            if (facts.cbSize.QuadPart <= 0 || static_cast<std::uint64_t>(facts.cbSize.QuadPart) > max_image_bytes)
            {
                return std::unexpected(make_failure("clipboard", 0, "encoded PNG is empty or too large"));
            }
            void const *const place = GlobalLock(memory);
            if (place == nullptr)
            {
                return std::unexpected(make_win32_failure("GlobalLock", GetLastError()));
            }
            auto const *const bytes = static_cast<std::uint8_t const *>(place);
            std::vector<std::uint8_t> out(bytes, bytes + static_cast<std::size_t>(facts.cbSize.QuadPart));
            GlobalUnlock(memory);
            return out;
        }

        [[nodiscard]] outcome<std::vector<std::uint8_t>> encode_hbitmap_to_png(HBITMAP bitmap)
        {
            com_scope const com;
            ComPtr<IWICImagingFactory> factory;
            if (HRESULT const hr = CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER,
                                                    IID_PPV_ARGS(&factory));
                FAILED(hr))
            {
                return std::unexpected(make_hresult_failure("WIC factory", hr));
            }
            ComPtr<IWICBitmap> wic_bitmap;
            // IgnoreAlpha: GDI screenshots and CF_DIB conversions commonly leave the alpha channel zero.
            if (HRESULT const hr = factory->CreateBitmapFromHBITMAP(bitmap, nullptr, WICBitmapIgnoreAlpha, &wic_bitmap);
                FAILED(hr))
            {
                return std::unexpected(make_hresult_failure("CreateBitmapFromHBITMAP", hr));
            }
            return encode_wic_source_to_png(*factory.Get(), *wic_bitmap.Get());
        }

        struct decoded_clipboard_image
        {
            std::vector<std::uint8_t> dib;
            std::vector<std::uint8_t> png;
        };

        [[nodiscard]] outcome<decoded_clipboard_image> decode_image_for_windows(
            std::span<std::uint8_t const> encoded_bytes, std::string_view uti)
        {
            if (encoded_bytes.empty() || encoded_bytes.size() > max_image_bytes)
            {
                return std::unexpected(make_failure("clipboard", 0, "image is empty or too large"));
            }
            com_scope const com;
            ComPtr<IWICImagingFactory> factory;
            if (HRESULT const hr = CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER,
                                                    IID_PPV_ARGS(&factory));
                FAILED(hr))
            {
                return std::unexpected(make_hresult_failure("WIC factory", hr));
            }
            HGLOBAL const input_mem = GlobalAlloc(GMEM_MOVEABLE, encoded_bytes.size());
            if (input_mem == nullptr)
            {
                return std::unexpected(make_win32_failure("GlobalAlloc", GetLastError()));
            }
            void *const dst = GlobalLock(input_mem);
            if (dst == nullptr)
            {
                DWORD const problem = GetLastError();
                GlobalFree(input_mem);
                return std::unexpected(make_win32_failure("GlobalLock", problem));
            }
            std::memcpy(dst, encoded_bytes.data(), encoded_bytes.size());
            GlobalUnlock(input_mem);

            ComPtr<IStream> input_stream;
            if (HRESULT const hr = CreateStreamOnHGlobal(input_mem, TRUE, &input_stream); FAILED(hr))
            {
                GlobalFree(input_mem);
                return std::unexpected(make_hresult_failure("CreateStreamOnHGlobal", hr));
            }
            ComPtr<IWICBitmapDecoder> decoder;
            if (HRESULT const hr = factory->CreateDecoderFromStream(input_stream.Get(), nullptr,
                                                                    WICDecodeMetadataCacheOnDemand, &decoder);
                FAILED(hr))
            {
                return std::unexpected(make_hresult_failure("WIC image decode", hr));
            }
            ComPtr<IWICBitmapFrameDecode> frame;
            if (HRESULT const hr = decoder->GetFrame(0, &frame); FAILED(hr))
            {
                return std::unexpected(make_hresult_failure("IWICBitmapDecoder::GetFrame", hr));
            }
            UINT width = 0;
            UINT height = 0;
            if (HRESULT const hr = frame->GetSize(&width, &height); FAILED(hr) || width == 0 || height == 0 ||
                                                                    width > 16384 || height > 16384)
            {
                return std::unexpected(make_hresult_failure("IWICBitmapFrameDecode::GetSize", hr));
            }
            ComPtr<IWICFormatConverter> converter;
            if (HRESULT const hr = factory->CreateFormatConverter(&converter); FAILED(hr))
            {
                return std::unexpected(make_hresult_failure("CreateFormatConverter", hr));
            }
            if (HRESULT const hr = converter->Initialize(frame.Get(), GUID_WICPixelFormat24bppBGR,
                                                         WICBitmapDitherTypeNone, nullptr, 0.0,
                                                         WICBitmapPaletteTypeCustom);
                FAILED(hr))
            {
                return std::unexpected(make_hresult_failure("IWICFormatConverter::Initialize", hr));
            }
            std::size_t const stride = padded_row(static_cast<int>(width));
            std::size_t const pixel_bytes = stride * static_cast<std::size_t>(height);
            std::vector<std::uint8_t> top_down(pixel_bytes);
            if (HRESULT const hr = converter->CopyPixels(nullptr, static_cast<UINT>(stride),
                                                         static_cast<UINT>(top_down.size()), top_down.data());
                FAILED(hr))
            {
                return std::unexpected(make_hresult_failure("CopyPixels", hr));
            }

            decoded_clipboard_image out;
            out.dib.resize(sizeof(BITMAPINFOHEADER) + pixel_bytes);
            BITMAPINFOHEADER header{};
            header.biSize = sizeof(header);
            header.biWidth = static_cast<LONG>(width);
            header.biHeight = static_cast<LONG>(height); // bottom-up
            header.biPlanes = 1;
            header.biBitCount = 24;
            header.biCompression = BI_RGB;
            header.biSizeImage = static_cast<DWORD>(pixel_bytes);
            std::memcpy(out.dib.data(), &header, sizeof(header));
            for (UINT row = 0; row < height; ++row)
            {
                std::memcpy(out.dib.data() + sizeof(header) + static_cast<std::size_t>(height - 1 - row) * stride,
                            top_down.data() + static_cast<std::size_t>(row) * stride, stride);
            }
            if (uti == "public.png" && has_png_signature(encoded_bytes))
            {
                out.png.assign(encoded_bytes.begin(), encoded_bytes.end());
            }
            else if (auto png = encode_wic_source_to_png(*factory.Get(), *converter.Get()); png)
            {
                out.png = std::move(*png);
            }
            return out;
        }
    }

    std::string normalize_newlines_to_lf(std::string_view text)
    {
        std::string out;
        out.reserve(text.size());
        for (std::size_t i = 0; i < text.size(); ++i)
        {
            if (text[i] == '\r')
            {
                if (i + 1 < text.size() && text[i + 1] == '\n')
                {
                    ++i;
                }
                out.push_back('\n');
            }
            else
            {
                out.push_back(text[i]);
            }
        }
        return out;
    }

    std::string normalize_newlines_to_crlf(std::string_view text)
    {
        std::string out;
        out.reserve(text.size() + text.size() / 16);
        for (std::size_t i = 0; i < text.size(); ++i)
        {
            if (text[i] == '\r')
            {
                if (i + 1 < text.size() && text[i + 1] == '\n')
                {
                    ++i;
                }
                out += "\r\n";
            }
            else if (text[i] == '\n')
            {
                out += "\r\n";
            }
            else
            {
                out.push_back(text[i]);
            }
        }
        return out;
    }

    outcome<clipboard_item> read_windows_clipboard(void *owner_window)
    {
        // Respect password managers and privacy-flagged clipboard entries.
        static UINT const exclude_format = RegisterClipboardFormatW(L"ExcludeClipboardContentFromMonitorProcessing");
        static UINT const png_format = RegisterClipboardFormatW(L"PNG");

        clipboard_guard guard;
        if (status const opened = open_clipboard(static_cast<HWND>(owner_window), guard); !opened)
        {
            return std::unexpected(opened.error());
        }
        clipboard_item result;
        result.sequence_number = GetClipboardSequenceNumber();

        if (exclude_format != 0 && IsClipboardFormatAvailable(exclude_format) != FALSE)
        {
            return result;
        }

        if (IsClipboardFormatAvailable(CF_UNICODETEXT) != FALSE)
        {
            if (HANDLE const handle = GetClipboardData(CF_UNICODETEXT); handle != nullptr)
            {
                std::size_t const max_chars = GlobalSize(handle) / sizeof(wchar_t);
                if (auto const *const wide = static_cast<wchar_t const *>(GlobalLock(handle));
                    wide != nullptr && max_chars > 0)
                {
                    std::size_t const length = wcsnlen(wide, max_chars);
                    std::string utf8 = normalize_newlines_to_lf(utf16_to_utf8(std::wstring_view{wide, length}));
                    GlobalUnlock(handle);
                    if (!utf8.empty() && utf8.size() <= max_text_bytes)
                    {
                        result.text_utf8 = std::move(utf8);
                        return result;
                    }
                }
            }
        }

        if (png_format != 0 && IsClipboardFormatAvailable(png_format) != FALSE)
        {
            if (HANDLE const handle = GetClipboardData(png_format); handle != nullptr)
            {
                std::size_t const size = GlobalSize(handle);
                if (size >= png_signature.size() && size <= max_image_bytes)
                {
                    if (auto const *const raw = static_cast<std::uint8_t const *>(GlobalLock(handle)); raw != nullptr)
                    {
                        std::span<std::uint8_t const> const span{raw, size};
                        if (has_png_signature(span))
                        {
                            result.image_png.assign(span.begin(), span.end());
                        }
                        GlobalUnlock(handle);
                        if (!result.image_png.empty())
                        {
                            return result;
                        }
                    }
                }
            }
        }

        if (IsClipboardFormatAvailable(CF_BITMAP) != FALSE)
        {
            if (auto const bitmap = static_cast<HBITMAP>(GetClipboardData(CF_BITMAP)); bitmap != nullptr)
            {
                // Copy the bitmap before encoding so we don't keep the clipboard locked during WIC work.
                HBITMAP const copy = static_cast<HBITMAP>(CopyImage(bitmap, IMAGE_BITMAP, 0, 0, LR_CREATEDIBSECTION));
                guard.close();
                if (copy != nullptr)
                {
                    outcome<std::vector<std::uint8_t>> encoded = encode_hbitmap_to_png(copy);
                    DeleteObject(copy);
                    if (encoded)
                    {
                        result.image_png = std::move(*encoded);
                        return result;
                    }
                    return std::unexpected(encoded.error());
                }
            }
        }

        return result;
    }

    outcome<std::uint32_t> write_windows_clipboard_text(void *owner_window, std::string_view utf8)
    {
        if (utf8.empty() || utf8.size() > max_text_bytes)
        {
            return std::unexpected(make_failure("clipboard", 0, "text is empty or too large"));
        }
        std::wstring const wide = utf8_to_utf16(normalize_newlines_to_crlf(utf8));
        if (wide.empty())
        {
            return std::unexpected(make_failure("clipboard", 0, "UTF-8 text could not be converted"));
        }
        std::size_t const bytes = (wide.size() + 1) * sizeof(wchar_t);
        std::span<std::uint8_t const> const span{reinterpret_cast<std::uint8_t const *>(wide.c_str()), bytes};

        clipboard_guard guard;
        if (status const opened = open_clipboard(static_cast<HWND>(owner_window), guard); !opened)
        {
            return std::unexpected(opened.error());
        }
        if (EmptyClipboard() == FALSE)
        {
            return std::unexpected(make_win32_failure("EmptyClipboard", GetLastError()));
        }
        if (DWORD const problem = give_to_clipboard(CF_UNICODETEXT, span); problem != ERROR_SUCCESS)
        {
            return std::unexpected(make_win32_failure("SetClipboardData", problem));
        }
        guard.close();
        return GetClipboardSequenceNumber();
    }

    outcome<std::uint32_t> write_windows_clipboard_image(void *owner_window,
                                                         std::span<std::uint8_t const> encoded_bytes,
                                                         std::string_view uti)
    {
        outcome<decoded_clipboard_image> decoded = decode_image_for_windows(encoded_bytes, uti);
        if (!decoded)
        {
            return std::unexpected(decoded.error());
        }
        static UINT const png_format = RegisterClipboardFormatW(L"PNG");

        clipboard_guard guard;
        if (status const opened = open_clipboard(static_cast<HWND>(owner_window), guard); !opened)
        {
            return std::unexpected(opened.error());
        }
        if (EmptyClipboard() == FALSE)
        {
            return std::unexpected(make_win32_failure("EmptyClipboard", GetLastError()));
        }
        if (DWORD const problem = give_to_clipboard(CF_DIB, decoded->dib); problem != ERROR_SUCCESS)
        {
            return std::unexpected(make_win32_failure("SetClipboardData", problem));
        }
        if (png_format != 0 && !decoded->png.empty())
        {
            static_cast<void>(give_to_clipboard(png_format, decoded->png));
        }
        guard.close();
        return GetClipboardSequenceNumber();
    }
}
