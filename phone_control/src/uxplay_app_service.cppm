// SPDX-License-Identifier: GPL-3.0-or-later
// The companion app on the phone: whether it is installed
// (com.apple.mobile.installation_proxy) and starting it (the CoreDevice
// service com.apple.coredevice.appservice inside the developer tunnel).
//
// The wire formats here follow what the pymobiledevice3 project found out
// about them (https://github.com/doronz88/pymobiledevice3, GPL-3.0).
export module uxplay_app_service;

import std;
import uxplay_status;
import uxplay_usbmux;

export namespace uxplay
{
    // The bundle identifier of the companion app "MirrorDock Helper".
    inline constexpr std::string_view companion_bundle_id = "com.mirrordock.helper";

    // the iPhone on the cable (the last one usbmuxd lists), when there is one
    [[nodiscard]] outcome<usbmux_device> phone_on_cable();

    // Whether the app `bundle_id` is installed on the phone on the cable.
    [[nodiscard]] outcome<bool> app_installed(std::string_view bundle_id);

    // Starts the app `bundle_id` on the phone on the cable (bringing it to
    // the foreground).  Succeeds when the phone accepted the request.
    [[nodiscard]] status launch_app(std::string_view bundle_id);
}
