// SPDX-License-Identifier: GPL-3.0-or-later
module uxplay_app_service;

import std;
import uxplay_status;
import uxplay_log;
import uxplay_byte_stream;
import uxplay_property_list;
import uxplay_lockdown;
import uxplay_device_tunnel;
import uxplay_core_device;
import uxplay_remote_xpc;
import uxplay_usbmux;

namespace uxplay
{
    namespace
    {
        constexpr std::string_view installation_proxy_service = "com.apple.mobile.installation_proxy";
        constexpr std::string_view appservice_name = "com.apple.coredevice.appservice";
        constexpr std::string_view launch_feature = "com.apple.coredevice.feature.launchapplication";
        constexpr std::string_view launch_action = "com.apple.coredevice.action.launchapplication";
        constexpr std::chrono::milliseconds lookup_patience{5000};
        constexpr std::chrono::milliseconds launch_patience{8000};
    }

    outcome<usbmux_device> phone_on_cable()
    {
        outcome<std::vector<usbmux_device>> const devices = usbmux_devices();
        if (!devices)
        {
            return std::unexpected(devices.error());
        }
        std::optional<usbmux_device> found;
        for (usbmux_device const &device : *devices)
        {
            if (device.over_cable)
            {
                found = device;
            }
        }
        if (!found)
        {
            return std::unexpected(make_failure("usbmux", 0, "no iPhone is on the cable"));
        }
        return *found;
    }

    outcome<bool> app_installed(std::string_view bundle_id)
    {
        outcome<usbmux_device> const device = phone_on_cable();
        if (!device)
        {
            return std::unexpected(device.error());
        }
        outcome<std::unique_ptr<lockdown_session>> const lockdown = lockdown_session::open(*device);
        if (!lockdown)
        {
            return std::unexpected(lockdown.error());
        }
        outcome<std::unique_ptr<byte_stream>> service = (*lockdown)->start_service(installation_proxy_service);
        if (!service)
        {
            return std::unexpected(service.error());
        }
        (*service)->set_read_patience(lookup_patience);
        property_list options;
        std::array<std::string, 1> const bundles{std::string{bundle_id}};
        options.set_text_array("BundleIDs", bundles);
        options.set_text("ApplicationType", "Any");
        property_list request;
        request.set_text("Command", "Lookup");
        request.set_list("ClientOptions", std::move(options));
        if (status const sent = send_property_list(**service, request); !sent)
        {
            return std::unexpected(sent.error());
        }
        // an answer about another request may come first
        for (int attempt = 0; attempt < 8; ++attempt)
        {
            outcome<property_list> const answer = receive_property_list(**service);
            if (!answer)
            {
                return std::unexpected(answer.error());
            }
            if (answer->root().item("LookupResult").present())
            {
                return answer->root().item("LookupResult").item(bundle_id).present();
            }
            if (answer->root().item("Error").present())
            {
                return std::unexpected(make_failure(
                    "installation_proxy", 0,
                    answer->root().item("Error").text().value_or("the phone refused the lookup")));
            }
            // the phone finished without naming the app: it is not installed
            if (answer->root().item("Status").text() == "Complete")
            {
                return false;
            }
        }
        return std::unexpected(make_failure("installation_proxy", 0, "the phone gave no lookup result"));
    }

    status launch_app(std::string_view bundle_id)
    {
        outcome<usbmux_device> const device = phone_on_cable();
        if (!device)
        {
            return std::unexpected(device.error());
        }
        outcome<std::unique_ptr<lockdown_session>> const lockdown = lockdown_session::open(*device);
        if (!lockdown)
        {
            return std::unexpected(lockdown.error());
        }
        outcome<std::unique_ptr<device_tunnel>> tunnel = device_tunnel::open(**lockdown);
        if (!tunnel)
        {
            return std::unexpected(tunnel.error());
        }
        outcome<std::unique_ptr<service_directory>> const directory =
            service_directory::open(**tunnel, (*lockdown)->host_identity());
        if (!directory)
        {
            return std::unexpected(directory.error());
        }
        if (!(*directory)->offers(appservice_name))
        {
            return std::unexpected(make_failure("appservice", 0, "the phone does not offer the app service (Developer Mode is off?)"));
        }
        outcome<std::unique_ptr<remote_xpc_connection>> connection = (*directory)->connect(appservice_name);
        if (!connection)
        {
            return std::unexpected(connection.error());
        }
        xpc_value specifier = xpc_value::of_dictionary();
        specifier.set("bundleIdentifier", xpc_value::of_text(bundle_id));
        xpc_value input = xpc_value::of_dictionary();
        input.set("applicationSpecifier", std::move(specifier));
        input.set("options", xpc_value::of_dictionary());
        outcome<xpc_value> const answer = core_device_invoke(**connection, launch_feature, launch_action, input,
                                                             launch_patience);
        if (answer)
        {
            return {};
        }
        // some iOS versions take the feature without naming the action
        outcome<xpc_value> const retry =
            core_device_invoke(**connection, launch_feature, {}, input, launch_patience);
        if (retry)
        {
            return {};
        }
        return std::unexpected(make_failure("appservice", answer.error().code, answer.error().describe()));
    }
}
