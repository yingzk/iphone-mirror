// SPDX-License-Identifier: GPL-3.0-or-later
// Listens on TCP port 47321 (loopback of the phone, reached by the PC through
// usbmuxd) for text from MirrorDock.  One frame is a big-endian 32-bit length,
// one command byte and the UTF-8 text:
//   1 insert, 2 backspace, 3 newline.
// The answer is one byte: 0 when done, 1 when refused.
import Foundation
import Network

final class TextChannelServer
{
    typealias Handler = (_ command: UInt8, _ text: String) -> Bool

    private var listener: NWListener?
    private let queue = DispatchQueue(label: "com.mirrordock.keyboard.channel")
    private let handler: Handler

    init(handler: @escaping Handler)
    {
        self.handler = handler
    }

    func start()
    {
        stop()
        let parameters = NWParameters.tcp
        parameters.allowLocalEndpointReuse = true
        guard let port = NWEndpoint.Port(rawValue: 47321),
              let listener = try? NWListener(using: parameters, on: port)
        else
        {
            return
        }
        listener.newConnectionHandler =
        { [weak self] connection in
            self?.accept(connection)
        }
        listener.start(queue: queue)
        self.listener = listener
    }

    func stop()
    {
        listener?.cancel()
        listener = nil
    }

    private func accept(_ connection: NWConnection)
    {
        connection.start(queue: queue)
        receive(connection, buffer: Data())
    }

    private func receive(_ connection: NWConnection, buffer: Data)
    {
        connection.receive(minimumIncompleteLength: 1, maximumLength: 64 * 1024)
        { [weak self] data, _, complete, _ in
            guard let self else
            {
                connection.cancel()
                return
            }
            var pending = buffer
            if let data
            {
                pending.append(data)
            }
            while pending.count >= 4
            {
                let length = pending.prefix(4).reduce(0) { ($0 << 8) | Int($1) }
                if length < 1 || length > 1_000_000
                {
                    connection.cancel()
                    return
                }
                if pending.count < 4 + length
                {
                    break
                }
                let frame = pending.subdata(in: 4..<(4 + length))
                pending.removeFirst(4 + length)
                let command = frame[frame.startIndex]
                let text = String(data: frame.dropFirst(), encoding: .utf8) ?? ""
                var accepted = false
                DispatchQueue.main.sync
                {
                    accepted = self.handler(command, text)
                }
                connection.send(content: Data([accepted ? 0 : 1]), completion: .contentProcessed { _ in })
            }
            if complete
            {
                connection.cancel()
                return
            }
            self.receive(connection, buffer: pending)
        }
    }
}
