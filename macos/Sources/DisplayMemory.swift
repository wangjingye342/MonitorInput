import Foundation

// Only samples from the active, local input enter this state machine. A
// temporary mirror is a separate fact, never a user's return preference.
final class DisplayMemory {
    enum Action: Equatable { case mirror(Bool), hdr(Bool) }
    private let defaults: UserDefaults
    private var key = ""
    private var restoring = true
    private var layoutReady = false
    private var attempts = 0
    private var waitUntil: TimeInterval = 0
    private var lastSample: (Bool, Bool?, TimeInterval)?

    init(defaults: UserDefaults = .standard) { self.defaults = defaults }
    private func pref(_ key: String, _ name: String) -> String { "display.\(key).\(name)" }
    func mirror(_ key: String) -> Bool { defaults.bool(forKey: pref(key, "mirror")) }
    func hdr(_ key: String) -> Bool { defaults.object(forKey: pref(key, "hdr")) as? Bool ?? true }
    func temporary(_ key: String) -> Bool { defaults.bool(forKey: pref(key, "temporaryMirror")) }

    func reset(_ model: String) {
        key = model
        restoring = true
        layoutReady = false
        attempts = 0
        waitUntil = 0
        lastSample = nil
    }
    func setTemporary(_ flag: Bool, for model: String) {
        guard !model.isEmpty else { return }
        defaults.set(flag, forKey: pref(model, "temporaryMirror"))
        reset(model)
    }
    func prefer(_ action: Action, for model: String) {
        guard !model.isEmpty else { return }
        switch action {
        case .mirror(let on): defaults.set(on, forKey: pref(model, "mirror"))
        case .hdr(let on): defaults.set(on, forKey: pref(model, "hdr"))
        }
        reset(model)
    }

    // Called just before a local DDC write or after two stable polls. Never
    // learn a transient SDR fallback or a layout we have yet to restore.
    func remember(_ model: String, mirrored: Bool?, hdr: Bool?) {
        guard model == key, !model.isEmpty, !temporary(model), layoutReady else { return }
        if let mirrored, mirror(model) != mirrored {
            defaults.set(mirrored, forKey: pref(model, "mirror"))
        }
        if !restoring, let hdr, self.hdr(model) != hdr {
            defaults.set(hdr, forKey: pref(model, "hdr"))
        }
    }

    func local(_ model: String, mirrored: Bool?, hdr: Bool?, now: TimeInterval) -> Action? {
        guard !model.isEmpty else { return nil }
        if key != model { reset(model) }
        guard now >= waitUntil else { return nil }
        if layoutReady && temporary(model) && mirrored != nil { reset(model) }
        if !layoutReady {
            if let mirrored, mirrored != mirror(model) {
                guard attempts < 3 else { return nil }
                attempts += 1
                waitUntil = now + 2
                return .mirror(mirror(model))
            }
            if temporary(model) && mirrored != nil {
                defaults.removeObject(forKey: pref(model, "temporaryMirror"))
            }
            // A closed laptop lid can make the built-in panel unavailable.
            // HDR still belongs to the external screen in that case.
            layoutReady = true
            attempts = 0
        }
        if restoring, let hdr {
            if hdr != self.hdr(model) {
                guard attempts < 3 else { return nil }
                attempts += 1
                waitUntil = now + 2
                return .hdr(self.hdr(model))
            }
            restoring = false
        }
        if let mirrored {
            if let last = lastSample, last.0 == mirrored, last.1 == hdr {
                if now - last.2 >= 1.5 { remember(model, mirrored: mirrored, hdr: hdr) }
            } else {
                lastSample = (mirrored, hdr, now)
            }
        } else if let hdr, !restoring {
            // Desktop Macs can still remember HDR without a built-in mirror host.
            if let last = lastSample, last.1 == hdr {
                if now - last.2 >= 1.5 { remember(model, mirrored: nil, hdr: hdr) }
            } else {
                lastSample = (false, hdr, now)
            }
        }
        return nil
    }
}
