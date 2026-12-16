// SPDX-License-Identifier: GPL-3.0-or-later
// MirrorDock Helper: the companion app on the iPhone.  It imports the files
// that MirrorDock on the PC uploads into Documents/inbox/ (through
// house_arrest) into the photo library and writes outbox/result.json for the
// PC to read.
import Combine
import SwiftUI

@main
struct MirrorDockHelperApp: App
{
    @StateObject private var importer = PhotoImporter()
    @Environment(\.scenePhase) private var scenePhase
    // the app may already be in the foreground when the PC drops more files:
    // look at the inbox twice a second (it does nothing without .ready)
    private let inboxTimer = Timer.publish(every: 0.5, on: .main, in: .common).autoconnect()

    var body: some Scene
    {
        WindowGroup
        {
            ContentView(importer: importer)
                .onAppear { importer.importInbox() }
                .onReceive(inboxTimer)
                { _ in
                    importer.importInbox()
                }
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
