// SPDX-License-Identifier: GPL-3.0-or-later
import SwiftUI

struct ContentView: View
{
    @ObservedObject var importer: PhotoImporter

    var body: some View
    {
        VStack(spacing: 16)
        {
            Image(systemName: "photo.on.rectangle.angled")
                .font(.system(size: 48))
                .foregroundStyle(.tint)
            Text("MirrorDock Helper")
                .font(.title2.bold())
            Text("Drop pictures and videos onto the mirrored iPhone on your PC. They are saved to Photos automatically.")
                .multilineTextAlignment(.center)
                .foregroundStyle(.secondary)
            if !importer.status.isEmpty
            {
                Text(importer.status)
                    .font(.callout)
                    .multilineTextAlignment(.center)
            }
            Spacer()
        }
        .padding(24)
    }
}
