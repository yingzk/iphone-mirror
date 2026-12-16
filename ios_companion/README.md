# MirrorDock Helper (iPhone companion)

The companion app for MirrorDock 1.13 and later. It gives the PC two things the
iOS developer services do not offer on their own:

- **Pictures and videos into Photos.** Files dropped onto the mirrored iPhone
  are uploaded by the PC into this app's `Documents/inbox/` (through
  `com.apple.mobile.house_arrest` and AFC), followed by a marker file
  `inbox/.ready`. The app imports each file into the photo library (add-only
  access), deletes it and the marker, and writes `Documents/outbox/result.json`
  for the PC to read. While it is in the foreground it looks at the inbox
  twice a second, so an app that is already open picks up the next drop too.
- **Text from the PC's input method.** The MirrorDock keyboard extension
  listens on TCP port 47321, which the PC reaches over the USB cable through
  usbmuxd. Frames are a big-endian 32-bit length, one command byte (1 insert
  UTF-8 text, 2 backspace, 3 newline) and the text; the extension answers one
  byte (0 done, 1 refused). The extension needs **Allow Full Access**.

Bundle identifiers: app `com.mirrordock.helper`, keyboard
`com.mirrordock.helper.keyboard`.

## Building

The GitHub Actions workflow `.github/workflows/ios_companion.yml` builds an
unsigned IPA on a macOS runner and attaches it to tagged releases. Locally on a
Mac:

```sh
brew install xcodegen
cd ios_companion
xcodegen generate
xcodebuild -project MirrorDockHelper.xcodeproj -scheme MirrorDockHelper \
  -configuration Release -sdk iphoneos -derivedDataPath build \
  CODE_SIGNING_ALLOWED=NO CODE_SIGNING_REQUIRED=NO CODE_SIGN_IDENTITY="" build
```

## Installing

Sign the unsigned IPA with your own Apple ID (Sideloadly or AltStore). A free
Apple ID must sign it again every 7 days. Then add **MirrorDock Keyboard** in
Settings › General › Keyboard › Keyboards › Add New Keyboard and turn on
**Allow Full Access**. The first time a file is dropped, allow access to Photos
on the iPhone.

## Licence

GPL-3.0-or-later, like MirrorDock.
