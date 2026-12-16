// SPDX-License-Identifier: GPL-3.0-or-later
// MirrorDock Helper: the companion app on the iPhone.  It imports the files
// that MirrorDock on the PC uploads into Documents/inbox/ (through
// house_arrest) into the photo library and writes outbox/result.json for the
// PC to read.
import SwiftUI

@main
struct MirrorDockHelperApp: App
{
    @StateObject private var importer = PhotoImporter()
    @Environment(\.scenePhase) private var scenePhase

    var body: some Scene
    {
        WindowGroup
        {
            ContentView(importer: importer)
                .onAppear { importer.importInbox() }
                .onChange(of: scenePhase)
                { phase in
                    if phase == .active
                    {
                        importer.importInbox()
                    }
                }
        }
    }
}
