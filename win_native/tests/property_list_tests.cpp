// SPDX-License-Identifier: MIT
// Tests for the property-list layer that needs no iPhone: building arrays of
// texts, writing and reading back XML, and the JSON result file of the
// companion app.
import std;
import uxplay_status;
import uxplay_property_list;

namespace
{
    int failures = 0;

    void check(bool condition, std::string_view what)
    {
        std::println("{} {}", condition ? "ok:  " : "FAIL:", what);
        if (!condition)
        {
            ++failures;
        }
    }
}

int main()
{
    using uxplay::outcome;
    using uxplay::property_list;

    property_list list;
    std::array<std::string, 2> const bundles{"com.mirrordock.helper", "com.mirrordock.helper.keyboard"};
    list.set_text_array("BundleIDs", bundles);
    list.set_number("count", 42);
    list.set_flag("done", true);
    list.set_text("note", "hello");

    outcome<std::string> const xml = list.to_xml();
    check(xml.has_value(), "the list is written as XML");
    if (xml)
    {
        outcome<property_list> const parsed = property_list::parse(
            std::span<std::uint8_t const>{reinterpret_cast<std::uint8_t const *>(xml->data()), xml->size()});
        check(parsed.has_value(), "the XML is read back");
        if (parsed)
        {
            uxplay::property_node const root = parsed->root();
            uxplay::property_node const array = root.item("BundleIDs");
            check(array.size() == 2, "the text array keeps both entries");
            check(array.element(0).text() == "com.mirrordock.helper", "the first bundle id is intact");
            check(array.element(1).text() == "com.mirrordock.helper.keyboard", "the second bundle id is intact");
            check(root.item("count").number() == 42, "the number is intact");
            check(root.item("done").flag() == true, "the flag is intact");
            check(root.item("note").text() == "hello", "the text is intact");
            check(!root.item("missing").present(), "a missing key is absent");
        }
    }

    std::string_view const result = R"({"done": true, "saved": 3, "failed": 1, "error": "one reason"})";
    outcome<property_list> const json = property_list::parse_json(result);
    check(json.has_value(), "the companion app's result JSON is read");
    if (json)
    {
        uxplay::property_node const root = json->root();
        check(root.item("done").flag() == true, "done is true");
        check(root.item("saved").number() == 3, "saved is 3");
        check(root.item("failed").number() == 1, "failed is 1");
        check(root.item("error").text() == "one reason", "the error text is intact");
    }

    outcome<property_list> const broken = property_list::parse_json("not json");
    check(!broken.has_value(), "text that is not JSON is refused");

    std::println("{} failure(s)", failures);
    return failures == 0 ? 0 : 1;
}
