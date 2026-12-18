// The attribution the standard NDI SDK licence asks for (docs/reference/ndi-licensing.md):
// the trademark line in the About box, and a link to ndi.video next to every place the
// operator turns on or picks NDI. Windows is the reference: the strings are the
// literals of native-shell/CoreVideoPro.WinUI/Services/NdiAttribution.cs, and
// WinUI.Tests/NdiAttributionTests.cs checks this file carries the same ones.

import AppKit
import SwiftUI

enum NdiAttribution {
    static let websiteUrl = "https://ndi.video"
    static let websiteURL = URL(string: websiteUrl)!
    /// The small link shown beside NDI controls. The ® marks the first use on that surface.
    static let linkText = "NDI\u{00AE} \u{2014} ndi.video"
    /// Screen-reader help for the link (its name is the visible text).
    static let linkHelpText = "Opens ndi.video in your browser."
    /// The trademark line for the About box.
    static let trademarkNotice = "NDI\u{00AE} is a registered trademark of Vizrt NDI AB."
}

/// Windows `NdiAttributionLink`: "NDI® — ndi.video", opens https://ndi.video.
struct NdiAttributionLink: View {
    var body: some View {
        Link(NdiAttribution.linkText, destination: NdiAttribution.websiteURL)
            .font(.grotesk(11))
            .foregroundStyle(Studio.accent)
            .help(NdiAttribution.linkHelpText)
            .accessibilityLabel(NdiAttribution.linkText)
            .accessibilityHint(NdiAttribution.linkHelpText)
    }
}

/// The About box (app menu > About CoreVideo Pro): the standard panel plus the
/// third-party trademark lines a licence asks it to carry. Windows shows the same
/// lines in Settings > Health and support > About.
enum AboutPanel {
    static var credits: NSAttributedString {
        let body: [NSAttributedString.Key: Any] = [
            .font: NSFont.systemFont(ofSize: NSFont.smallSystemFontSize),
            .foregroundColor: NSColor.labelColor,
        ]
        let text = NSMutableAttributedString(string: NdiAttribution.trademarkNotice + "\n", attributes: body)
        var link = body
        link[.link] = NdiAttribution.websiteURL
        text.append(NSAttributedString(string: "ndi.video", attributes: link))
        let centred = NSMutableParagraphStyle()
        centred.alignment = .center
        text.addAttribute(.paragraphStyle, value: centred, range: NSRange(location: 0, length: text.length))
        return text
    }

    @MainActor
    static func show() {
        NSApplication.shared.orderFrontStandardAboutPanel(options: [.credits: credits])
    }
}
