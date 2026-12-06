import Combine
import Darwin
import Foundation

struct AudioMeterSample {
    struct Channel {
        let inputLevel: Int
        let outputLevel: Int
        let gainReductionDb: Double
    }

    let observation: AudioObservation
    let epoch: String
    let generation: Int
    let publishedAtNs: Double?
    let receivedAtNs: Double
    let channels: [String: Channel]
    let masterLevel: Int
    let left: Int
    let right: Int
    let loudnessLufs: Double
    let mixedFrameCount: Int
    let shortTermLufs: Double
    let momentaryLufs: Double
    let integratedLufs: Double
    let truePeakDbfs: Double
    let limiterActive: Bool
    let masteringRideDb: Double

    init?(_ event: JSONObject, receivedAtNs: Double) {
        guard event["type"] as? String == "audio-meters",
              let envelope = event["audioObservation"] as? JSONObject,
              let observation = AudioObservation(event), observation.sequence > 0,
              observation.ageMs.isFinite, observation.ageMs >= 0,
              let epoch = envelope["epoch"] as? String, !epoch.isEmpty,
              let generation = envelope["generation"] as? Int, generation > 0,
              let mix = event["audioMixSession"] as? JSONObject,
              let participants = mix["participants"] as? [JSONObject],
              let master = mix["masterLevel"] as? Int,
              let meter = mix["masterMeter"] as? JSONObject else { return nil }
        self.observation = observation
        self.epoch = epoch
        self.generation = generation
        self.receivedAtNs = receivedAtNs
        let stamp = (envelope["publishedAtNs"] as? NSNumber)?.doubleValue
        if envelope["clockDomain"] as? String == "darwin-monotonic-raw-ns-v1",
           let stamp, stamp.isFinite, stamp > 0, stamp <= receivedAtNs {
            publishedAtNs = stamp
        } else {
            publishedAtNs = nil
        }
        var rows: [String: Channel] = [:]
        for row in participants {
            guard let id = row["participantId"] as? String, !id.isEmpty else { continue }
            rows[id] = Channel(inputLevel: AudioConsolePolicy.inputLevel(row),
                               outputLevel: min(100, max(0, row["outputLevel"] as? Int ?? 0)),
                               gainReductionDb: (row["gainReductionDb"] as? NSNumber)?.doubleValue ?? 0)
        }
        channels = rows
        masterLevel = min(100, max(0, master))
        let sides = StudioFooterReadout.masterLevels(snapshot: event, fallback: masterLevel)
        left = sides.left
        right = sides.right
        loudnessLufs = (mix["loudnessLufs"] as? NSNumber)?.doubleValue ?? -120
        mixedFrameCount = (mix["mixedFrameCount"] as? NSNumber)?.intValue ?? 0
        shortTermLufs = (meter["shortTermLufs"] as? NSNumber)?.doubleValue ?? -120
        momentaryLufs = (meter["momentaryLufs"] as? NSNumber)?.doubleValue ?? -120
        integratedLufs = (meter["integratedLufs"] as? NSNumber)?.doubleValue ?? -120
        truePeakDbfs = (meter["truePeakDbfs"] as? NSNumber)?.doubleValue ?? -120
        limiterActive = mix["limiterActive"] as? Bool ?? false
        masteringRideDb = (mix["masteringRideDb"] as? NSNumber)?.doubleValue ?? 0
    }

    func stripReading(_ strip: AudioStrip) -> (level: Int, dimmed: Bool) {
        let channel = channels[strip.id]
        let dimmed = strip.muted || strip.sourceMuted
        return (dimmed ? channel?.inputLevel ?? 0 : channel?.outputLevel ?? 0, dimmed)
    }

    func warning(nowNs: Double) -> String? {
        let ageMs = publishedAtNs.map { (nowNs - $0) / 1_000_000 }
            ?? (observation.ageMs + max(0, nowNs - receivedAtNs) / 1_000_000)
        return AudioObservationPolicy.warning(ageMs: max(observation.ageMs, ageMs))
    }
}

/// SwiftUI meter views subscribe to this object independently of AppModel.
@MainActor
final class AudioMeterFeed: ObservableObject {
    @Published private(set) var latest: AudioMeterSample?

    static func clockNowNs() -> Double {
        Double(clock_gettime_nsec_np(CLOCK_MONOTONIC_RAW))
    }

    func observe(_ event: JSONObject, nowNs: Double? = nil) {
        guard let next = AudioMeterSample(event, receivedAtNs: nowNs ?? Self.clockNowNs()) else { return }
        if let latest {
            guard next.epoch == latest.epoch, next.generation == latest.generation,
                  next.observation.sequence > latest.observation.sequence else { return }
        }
        latest = next
    }

    func resetForProcess() {
        latest = nil
    }
}
