import Foundation

extension Timer {
    /// Keeps live pictures and state updating during AppKit menu tracking and live resize.
    @MainActor
    static func scheduledForOperatorUpdates(
        withTimeInterval interval: TimeInterval,
        block: @escaping @Sendable (Timer) -> Void
    ) -> Timer {
        let timer = Timer(timeInterval: interval, repeats: true, block: block)
        RunLoop.main.add(timer, forMode: .common)
        return timer
    }
}
