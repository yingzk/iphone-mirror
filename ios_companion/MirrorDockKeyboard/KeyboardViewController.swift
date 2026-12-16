// SPDX-License-Identifier: GPL-3.0-or-later
// MirrorDock keyboard: an almost empty keyboard that types the text committed
// with the input method of the PC (see TextChannelServer).  It needs "Allow
// Full Access" to listen on its port.
import UIKit

final class KeyboardViewController: UIInputViewController
{
    private var server: TextChannelServer?
    private let titleLabel = UILabel()
    private let hintLabel = UILabel()
    private let nextButton = UIButton(type: .system)

    override func viewDidLoad()
    {
        super.viewDidLoad()
        view.backgroundColor = .systemBackground
        titleLabel.text = "MirrorDock"
        titleLabel.font = .preferredFont(forTextStyle: .headline)
        titleLabel.textAlignment = .center
        hintLabel.text = "Text typed on your PC appears here."
        hintLabel.font = .preferredFont(forTextStyle: .footnote)
        hintLabel.textColor = .secondaryLabel
        hintLabel.textAlignment = .center
        hintLabel.numberOfLines = 0
        nextButton.setTitle("Switch keyboard", for: .normal)
        nextButton.addTarget(self, action: #selector(advanceToNextInputMode), for: .touchUpInside)
        let stack = UIStackView(arrangedSubviews: [titleLabel, hintLabel, nextButton])
        stack.axis = .vertical
        stack.alignment = .center
        stack.spacing = 8
        stack.translatesAutoresizingMaskIntoConstraints = false
        view.addSubview(stack)
        NSLayoutConstraint.activate([
            stack.centerXAnchor.constraint(equalTo: view.centerXAnchor),
            stack.centerYAnchor.constraint(equalTo: view.centerYAnchor),
            stack.leadingAnchor.constraint(greaterThanOrEqualTo: view.leadingAnchor, constant: 16),
            stack.trailingAnchor.constraint(lessThanOrEqualTo: view.trailingAnchor, constant: -16),
        ])
        let channel = TextChannelServer
        { [weak self] command, text in
            guard let self else
            {
                return false
            }
            switch command
            {
            case 1:
                if text.isEmpty
                {
                    return false
                }
                self.textDocumentProxy.insertText(text)
                return true
            case 2:
                self.textDocumentProxy.deleteBackward()
                return true
            case 3:
                self.textDocumentProxy.insertText("\n")
                return true
            default:
                return false
            }
        }
        server = channel
    }

    override func viewWillAppear(_ animated: Bool)
    {
        super.viewWillAppear(animated)
        server?.start()
    }

    override func viewWillDisappear(_ animated: Bool)
    {
        super.viewWillDisappear(animated)
        server?.stop()
    }
}
