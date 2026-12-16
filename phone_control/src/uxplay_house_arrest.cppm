// SPDX-License-Identifier: GPL-3.0-or-later
// house_arrest: the lockdown service that opens an app's Documents folder to
// this PC (VendDocuments).  Inside that connection the AFC protocol (Apple
// File Conduit) reads, writes, lists and removes files of that folder.
//
// The file formats follow what the libimobiledevice project found out about
// them (https://github.com/libimobiledevice/libimobiledevice, LGPL-2.1).
export module uxplay_house_arrest;

import std;
import uxplay_status;
import uxplay_lockdown;

export namespace uxplay
{
    class afc_session
    {
    public:
        // Opens the Documents folder of the app `bundle_id` on the phone on
        // the cable.  Fails when the app is not installed or does not share
        // its documents.
        [[nodiscard]] static outcome<std::unique_ptr<afc_session>> open(lockdown_session &lockdown,
                                                                        std::string_view bundle_id);

        ~afc_session();
        afc_session(afc_session const &) = delete;
        afc_session &operator=(afc_session const &) = delete;

        // creates one directory (the parent must exist); an existing one is
        // not an error
        [[nodiscard]] status make_directory(std::string_view path);
        [[nodiscard]] status write_file(std::string_view path, std::span<std::uint8_t const> data);
        [[nodiscard]] outcome<std::vector<std::uint8_t>> read_file(std::string_view path);
        [[nodiscard]] status remove_path(std::string_view path);
        // the names inside a directory (empty when there is no such directory)
        [[nodiscard]] outcome<std::vector<std::string>> list(std::string_view path);

    private:
        struct state;

        explicit afc_session(std::unique_ptr<state> created_state);

        std::unique_ptr<state> impl;
    };
}
