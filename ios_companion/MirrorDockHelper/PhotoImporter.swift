// SPDX-License-Identifier: GPL-3.0-or-later
// Saves every file of Documents/inbox/ into the photo library (add-only
// access), deletes each file that was saved and writes Documents/outbox/result.json:
//   {"done": true, "saved": <n>, "failed": <n>, "error": "<first reason>"}
import Foundation
import Photos
import UIKit

@MainActor
final class PhotoImporter: ObservableObject
{
    @Published var status = ""
    private var running = false

    private var documents: URL
    {
        FileManager.default.urls(for: .documentDirectory, in: .userDomainMask)[0]
    }

    private var inbox: URL
    {
        documents.appendingPathComponent("inbox", isDirectory: true)
    }

    private var outbox: URL
    {
        documents.appendingPathComponent("outbox", isDirectory: true)
    }

    private enum ImportError: LocalizedError
    {
        case unsupported
        case noPhotoAccess

        var errorDescription: String?
        {
            switch self
            {
            case .unsupported:
                return "not a picture or a video"
            case .noPhotoAccess:
                return "photo library access was not allowed"
            }
        }
    }

    func importInbox()
    {
        guard !running else
        {
            return
        }
        running = true
        Task
        {
            await run()
            running = false
        }
    }

    private func run() async
    {
        let manager = FileManager.default
        try? manager.createDirectory(at: inbox, withIntermediateDirectories: true)
        try? manager.createDirectory(at: outbox, withIntermediateDirectories: true)
        // the PC writes .ready after the last file has been uploaded; until
        // then the inbox may still be filling up
        let marker = inbox.appendingPathComponent(".ready")
        guard manager.fileExists(atPath: marker.path) else
        {
            return
        }
        let files: [URL]
        do
        {
            files = try manager
                .contentsOfDirectory(at: inbox, includingPropertiesForKeys: [.isRegularFileKey])
                .filter
                { url in
                    !url.lastPathComponent.hasPrefix(".")
                        && (try? url.resourceValues(forKeys: [.isRegularFileKey]).isRegularFile) == true
                }
                .sorted { $0.lastPathComponent < $1.lastPathComponent }
        }
        catch
        {
            files = []
        }
        if files.isEmpty
        {
            try? manager.removeItem(at: marker)
            writeResult(saved: 0, failed: 0, error: "")
            return
        }
        let authorization = await PHPhotoLibrary.requestAuthorization(for: .addOnly)
        guard authorization == .authorized || authorization == .limited else
        {
            try? manager.removeItem(at: marker)
            writeResult(saved: 0, failed: files.count, error: ImportError.noPhotoAccess.localizedDescription)
            status = "Photo library access was not allowed."
            return
        }
        var saved = 0
        var failed = 0
        var firstError = ""
        for url in files
        {
            status = "Saving \(saved + failed + 1) of \(files.count)…"
            do
            {
                try await save(url)
                try? manager.removeItem(at: url)
                saved += 1
            }
            catch
            {
                failed += 1
                if firstError.isEmpty
                {
                    firstError = "\(url.lastPathComponent): \(error.localizedDescription)"
                }
            }
        }
        try? manager.removeItem(at: marker)
        writeResult(saved: saved, failed: failed, error: firstError)
        status = saved > 0 ? "Saved \(saved) item(s) to Photos." : "Nothing could be saved."
    }

    private func save(_ url: URL) async throws
    {
        let extensionName = url.pathExtension.lowercased()
        let images: Set<String> = ["jpg", "jpeg", "png", "heic", "heif", "gif"]
        let videos: Set<String> = ["mp4", "mov", "m4v"]
        let isVideo = videos.contains(extensionName)
        guard isVideo || images.contains(extensionName) else
        {
            throw ImportError.unsupported
        }
        try await PHPhotoLibrary.shared().performChanges
        {
            let request = PHAssetCreationRequest.forAsset()
            let options = PHAssetResourceCreationOptions()
            options.shouldMoveFile = false
            request.addResource(with: isVideo ? .video : .photo, fileURL: url, options: options)
        }
    }

    private func writeResult(saved: Int, failed: Int, error: String)
    {
        let payload: [String: Any] = ["done": true, "saved": saved, "failed": failed, "error": error]
        guard let data = try? JSONSerialization.data(withJSONObject: payload) else
        {
            return
        }
        let target = outbox.appendingPathComponent("result.json")
        let temporary = outbox.appendingPathComponent("result.tmp")
        do
        {
            try data.write(to: temporary, options: .atomic)
            if FileManager.default.fileExists(atPath: target.path)
            {
                _ = try FileManager.default.replaceItemAt(target, withItemAt: temporary)
            }
            else
            {
                try FileManager.default.moveItem(at: temporary, to: target)
            }
        }
        catch
        {
            try? data.write(to: target, options: .atomic)
        }
    }
}
