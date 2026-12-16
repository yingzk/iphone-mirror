// SPDX-License-Identifier: GPL-3.0-or-later
module uxplay_house_arrest;

import std;
import uxplay_status;
import uxplay_log;
import uxplay_byte_stream;
import uxplay_property_list;
import uxplay_lockdown;

namespace uxplay
{
    namespace
    {
        constexpr std::string_view house_arrest_service = "com.apple.mobile.house_arrest";

        // AFC packet operations
        constexpr std::uint64_t afc_op_status = 0x00000001;
        constexpr std::uint64_t afc_op_data = 0x00000002;
        constexpr std::uint64_t afc_op_read_dir = 0x00000003;
        constexpr std::uint64_t afc_op_remove_path = 0x00000008;
        constexpr std::uint64_t afc_op_make_dir = 0x00000009;
        constexpr std::uint64_t afc_op_file_write = 0x0000000C;
        constexpr std::uint64_t afc_op_file_read = 0x0000000D;
        constexpr std::uint64_t afc_op_file_close = 0x0000000F;
        constexpr std::uint64_t afc_op_file_open = 0x00000013;
        // open modes
        constexpr std::uint64_t afc_mode_read = 1;
        constexpr std::uint64_t afc_mode_write = 3;
        // AFC status codes
        constexpr std::uint64_t afc_success = 0;
        constexpr std::uint64_t afc_object_exists = 17;
        constexpr std::uint64_t afc_object_not_found = 8;
        constexpr std::size_t afc_header_bytes = 40;
        constexpr std::size_t afc_chunk_bytes = 32 * 1024;
        constexpr std::size_t afc_longest_reply = 64 * 1024 * 1024;

        void put_u64(std::span<std::uint8_t, 8> target, std::uint64_t value)
        {
            for (std::size_t index = 0; index < 8; ++index)
            {
                target[index] = static_cast<std::uint8_t>(value >> (8 * index));
            }
        }

        [[nodiscard]] std::uint64_t get_u64(std::span<std::uint8_t const> source)
        {
            std::uint64_t value = 0;
            for (std::size_t index = 0; index < std::min<std::size_t>(8, source.size()); ++index)
            {
                value |= static_cast<std::uint64_t>(source[index]) << (8 * index);
            }
            return value;
        }

        [[nodiscard]] std::vector<std::uint8_t> with_path(std::string_view path)
        {
            std::vector<std::uint8_t> bytes(path.begin(), path.end());
            bytes.push_back(0);
            return bytes;
        }

        [[nodiscard]] std::vector<std::uint8_t> with_handle(std::uint64_t handle,
                                                            std::span<std::uint8_t const> extra = {})
        {
            std::vector<std::uint8_t> bytes(8 + extra.size());
            put_u64(std::span<std::uint8_t, 8>{bytes.data(), 8}, handle);
            std::copy(extra.begin(), extra.end(), bytes.begin() + 8);
            return bytes;
        }

        [[nodiscard]] std::string status_words(std::uint64_t code)
        {
            switch (code)
            {
            case afc_success:
                return "success";
            case afc_object_not_found:
                return "no such file or directory";
            case afc_object_exists:
                return "already exists";
            default:
                return std::format("AFC status {}", code);
            }
        }

        // the entries of a NUL-separated list
        [[nodiscard]] std::vector<std::string> split_nul(std::span<std::uint8_t const> data)
        {
            std::vector<std::string> entries;
            std::size_t start = 0;
            while (start < data.size())
            {
                std::size_t end = start;
                while (end < data.size() && data[end] != 0)
                {
                    ++end;
                }
                if (end > start)
                {
                    entries.emplace_back(reinterpret_cast<char const *>(data.data() + start), end - start);
                }
                start = end + 1;
            }
            return entries;
        }
    }

    struct afc_session::state
    {
        std::unique_ptr<byte_stream> stream;
        std::uint64_t next_packet = 1;

        struct reply
        {
            std::uint64_t code = 0;
            std::vector<std::uint8_t> data;
        };

        [[nodiscard]] outcome<reply> transact(std::uint64_t operation, std::span<std::uint8_t const> payload)
        {
            std::array<std::uint8_t, afc_header_bytes> header{};
            std::string_view const magic = "CFA6LPAA";
            std::copy(magic.begin(), magic.end(), header.begin());
            std::uint64_t const length = afc_header_bytes + payload.size();
            put_u64(std::span<std::uint8_t, 8>{header.data() + 8, 8}, length);
            put_u64(std::span<std::uint8_t, 8>{header.data() + 16, 8}, length);
            put_u64(std::span<std::uint8_t, 8>{header.data() + 24, 8}, next_packet++);
            put_u64(std::span<std::uint8_t, 8>{header.data() + 32, 8}, operation);
            if (status const sent = stream->write_all(header); !sent)
            {
                return std::unexpected(sent.error());
            }
            if (!payload.empty())
            {
                if (status const sent = stream->write_all(payload); !sent)
                {
                    return std::unexpected(sent.error());
                }
            }
            for (;;)
            {
                std::array<std::uint8_t, afc_header_bytes> answer{};
                if (status const read = stream->read_exact(answer); !read)
                {
                    return std::unexpected(read.error());
                }
                if (!std::equal(magic.begin(), magic.end(), answer.begin()))
                {
                    return std::unexpected(make_failure("AFC header", 0, "the phone's answer has another signature"));
                }
                std::uint64_t const entire = get_u64(std::span<std::uint8_t const>{answer.data() + 8, 8});
                std::uint64_t const this_length = get_u64(std::span<std::uint8_t const>{answer.data() + 16, 8});
                std::uint64_t const reply_operation = get_u64(std::span<std::uint8_t const>{answer.data() + 32, 8});
                if (this_length < afc_header_bytes || this_length > afc_longest_reply)
                {
                    return std::unexpected(make_failure("AFC header", static_cast<std::int64_t>(this_length),
                                                        "the phone's answer has an impossible length"));
                }
                std::vector<std::uint8_t> body(static_cast<std::size_t>(this_length - afc_header_bytes));
                if (!body.empty())
                {
                    if (status const read = stream->read_exact(body); !read)
                    {
                        return std::unexpected(read.error());
                    }
                }
                if (reply_operation == afc_op_status)
                {
                    reply result;
                    result.code = body.empty() ? 0 : get_u64(body);
                    if (body.size() > 8)
                    {
                        result.data.assign(body.begin() + 8, body.end());
                    }
                    return result;
                }
                if (reply_operation == afc_op_data)
                {
                    reply result;
                    result.code = afc_success;
                    result.data = std::move(body);
                    // a long answer comes in several DATA packets
                    while (result.data.size() + afc_header_bytes < entire)
                    {
                        std::array<std::uint8_t, afc_header_bytes> more{};
                        if (status const read = stream->read_exact(more); !read)
                        {
                            return std::unexpected(read.error());
                        }
                        std::uint64_t const more_length = get_u64(std::span<std::uint8_t const>{more.data() + 16, 8});
                        if (more_length < afc_header_bytes || more_length > afc_longest_reply)
                        {
                            return std::unexpected(make_failure("AFC header", static_cast<std::int64_t>(more_length),
                                                                "the phone's answer has an impossible length"));
                        }
                        std::vector<std::uint8_t> piece(static_cast<std::size_t>(more_length - afc_header_bytes));
                        if (!piece.empty())
                        {
                            if (status const read = stream->read_exact(piece); !read)
                            {
                                return std::unexpected(read.error());
                            }
                        }
                        result.data.insert(result.data.end(), piece.begin(), piece.end());
                        if (get_u64(std::span<std::uint8_t const>{more.data() + 32, 8}) == afc_op_status)
                        {
                            break;
                        }
                    }
                    return result;
                }
                return std::unexpected(make_failure("AFC answer", static_cast<std::int64_t>(reply_operation),
                                                    "the phone sent an operation this end does not know"));
            }
        }

        [[nodiscard]] outcome<std::uint64_t> open_file(std::string_view path, std::uint64_t mode)
        {
            std::vector<std::uint8_t> payload(8);
            put_u64(std::span<std::uint8_t, 8>{payload.data(), 8}, mode);
            std::vector<std::uint8_t> const name = with_path(path);
            payload.insert(payload.end(), name.begin(), name.end());
            outcome<reply> const answer = transact(afc_op_file_open, payload);
            if (!answer)
            {
                return std::unexpected(answer.error());
            }
            if (answer->code != afc_success)
            {
                return std::unexpected(make_failure("AFC open", static_cast<std::int64_t>(answer->code),
                                                    status_words(answer->code)));
            }
            return answer->data.size() >= 8 ? get_u64(answer->data) : std::uint64_t{0};
        }

        [[nodiscard]] status close_file(std::uint64_t handle)
        {
            outcome<reply> const answer = transact(afc_op_file_close, with_handle(handle));
            if (!answer)
            {
                return std::unexpected(answer.error());
            }
            if (answer->code != afc_success)
            {
                return std::unexpected(make_failure("AFC close", static_cast<std::int64_t>(answer->code), status_words(answer->code)));
            }
            return {};
        }
    };

    afc_session::afc_session(std::unique_ptr<state> created_state)
        : impl{std::move(created_state)}
    {
    }

    afc_session::~afc_session() = default;

    outcome<std::unique_ptr<afc_session>> afc_session::open(lockdown_session &lockdown, std::string_view bundle_id)
    {
        outcome<std::unique_ptr<byte_stream>> service = lockdown.start_service(house_arrest_service);
        if (!service)
        {
            return std::unexpected(service.error());
        }
        property_list request;
        request.set_text("Command", "VendDocuments");
        request.set_text("Identifier", bundle_id);
        if (status const sent = send_property_list(**service, request); !sent)
        {
            return std::unexpected(sent.error());
        }
        outcome<property_list> const answer = receive_property_list(**service);
        if (!answer)
        {
            return std::unexpected(answer.error());
        }
        std::string const status_text = answer->root().item("Status").text().value_or("");
        if (status_text != "Complete")
        {
            std::string const error = answer->root().item("Error").text().value_or("");
            return std::unexpected(make_failure(
                "house_arrest", 0,
                std::format("the phone did not open the app's documents ({} {})",
                            status_text.empty() ? "no status" : status_text, error.empty() ? "no reason" : error)));
        }
        auto created = std::make_unique<state>();
        created->stream = std::move(*service);
        return std::unique_ptr<afc_session>{new afc_session{std::move(created)}};
    }

    status afc_session::make_directory(std::string_view path)
    {
        outcome<state::reply> const answer = impl->transact(afc_op_make_dir, with_path(path));
        if (!answer)
        {
            return std::unexpected(answer.error());
        }
        if (answer->code != afc_success && answer->code != afc_object_exists)
        {
            return std::unexpected(make_failure("AFC make directory", static_cast<std::int64_t>(answer->code),
                                status_words(answer->code)));
        }
        return {};
    }

    status afc_session::write_file(std::string_view path, std::span<std::uint8_t const> data)
    {
        outcome<std::uint64_t> const handle = impl->open_file(path, afc_mode_write);
        if (!handle)
        {
            return std::unexpected(handle.error());
        }
        std::size_t offset = 0;
        while (offset < data.size())
        {
            std::size_t const size = std::min(afc_chunk_bytes, data.size() - offset);
            std::vector<std::uint8_t> payload = with_handle(*handle, data.subspan(offset, size));
            outcome<state::reply> const answer = impl->transact(afc_op_file_write, payload);
            if (!answer)
            {
                static_cast<void>(impl->close_file(*handle));
                return std::unexpected(answer.error());
            }
            if (answer->code != afc_success)
            {
                static_cast<void>(impl->close_file(*handle));
                return std::unexpected(make_failure("AFC write", static_cast<std::int64_t>(answer->code), status_words(answer->code)));
            }
            offset += size;
        }
        return impl->close_file(*handle);
    }

    outcome<std::vector<std::uint8_t>> afc_session::read_file(std::string_view path)
    {
        outcome<std::uint64_t> const handle = impl->open_file(path, afc_mode_read);
        if (!handle)
        {
            return std::unexpected(handle.error());
        }
        std::vector<std::uint8_t> content;
        for (;;)
        {
            std::vector<std::uint8_t> payload(16);
            put_u64(std::span<std::uint8_t, 8>{payload.data(), 8}, *handle);
            put_u64(std::span<std::uint8_t, 8>{payload.data() + 8, 8}, afc_chunk_bytes);
            outcome<state::reply> const answer = impl->transact(afc_op_file_read, payload);
            if (!answer)
            {
                static_cast<void>(impl->close_file(*handle));
                return std::unexpected(answer.error());
            }
            if (answer->code != afc_success)
            {
                static_cast<void>(impl->close_file(*handle));
                return std::unexpected(make_failure("AFC read", static_cast<std::int64_t>(answer->code),
                                                    status_words(answer->code)));
            }
            if (answer->data.empty())
            {
                break;
            }
            content.insert(content.end(), answer->data.begin(), answer->data.end());
            if (content.size() > afc_longest_reply)
            {
                break;
            }
        }
        if (status const closed = impl->close_file(*handle); !closed)
        {
            return std::unexpected(closed.error());
        }
        return content;
    }

    status afc_session::remove_path(std::string_view path)
    {
        outcome<state::reply> const answer = impl->transact(afc_op_remove_path, with_path(path));
        if (!answer)
        {
            return std::unexpected(answer.error());
        }
        if (answer->code != afc_success && answer->code != afc_object_not_found)
        {
            return std::unexpected(make_failure("AFC remove", static_cast<std::int64_t>(answer->code), status_words(answer->code)));
        }
        return {};
    }

    outcome<std::vector<std::string>> afc_session::list(std::string_view path)
    {
        outcome<state::reply> const answer = impl->transact(afc_op_read_dir, with_path(path));
        if (!answer)
        {
            return std::unexpected(answer.error());
        }
        if (answer->code == afc_object_not_found)
        {
            return std::vector<std::string>{};
        }
        if (answer->code != afc_success)
        {
            return std::unexpected(make_failure("AFC list", static_cast<std::int64_t>(answer->code),
                                                status_words(answer->code)));
        }
        std::vector<std::string> entries = split_nul(answer->data);
        std::erase(entries, ".");
        std::erase(entries, "..");
        return entries;
    }
}
