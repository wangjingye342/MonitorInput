import Foundation

@main
struct MemoryTests {
    static func main() {
        let suite = "MonitorInputTests." + UUID().uuidString
        let defaults = UserDefaults(suiteName: suite)!
        defer { defaults.removePersistentDomain(forName: suite) }
        let key = "LHC907D"
        var m = DisplayMemory(defaults: defaults)
        precondition(!m.mirror(key) && m.hdr(key))
        m.setTemporary(true, for: key)
        m = DisplayMemory(defaults: defaults)
        precondition(m.temporary(key))
        precondition(m.local(key, mirrored: true, hdr: false, now: 1) == .mirror(false))
        precondition(m.local(key, mirrored: false, hdr: false, now: 2) == nil)
        precondition(m.local(key, mirrored: false, hdr: false, now: 4) == .hdr(true))
        precondition(!m.temporary(key))
        precondition(m.local(key, mirrored: false, hdr: true, now: 7) == nil)
        // The user deliberately changed both settings.
        _ = m.local(key, mirrored: true, hdr: false, now: 12)
        _ = m.local(key, mirrored: true, hdr: false, now: 16)
        precondition(m.mirror(key) && !m.hdr(key))
        m = DisplayMemory(defaults: defaults)
        precondition(m.local(key, mirrored: false, hdr: true, now: 20) == .mirror(true))
        precondition(m.local(key, mirrored: true, hdr: true, now: 24) == .hdr(false))
        m.setTemporary(true, for: key)
        m.remember(key, mirrored: false, hdr: true)
        precondition(m.mirror(key) && !m.hdr(key))
        precondition(!m.mirror("ABC1234") && m.hdr("ABC1234"))
        precondition(m.local("ABC1234", mirrored: nil, hdr: nil, now: 30) == nil)
        precondition(m.local("ABC1234", mirrored: nil, hdr: false, now: 34) == .hdr(true))
        for t in [38.0,42.0] {
            precondition(m.local("ABC1234", mirrored: nil, hdr: false, now: t) == .hdr(true))
        }
        precondition(m.local("ABC1234", mirrored: nil, hdr: false, now: 48) == nil)
        precondition(m.hdr("ABC1234"))
        m.setTemporary(true, for: key)
        precondition(m.local(key, mirrored: nil, hdr: true, now: 52) == .hdr(false))
        precondition(m.local(key, mirrored: false, hdr: false, now: 57) == .mirror(true))
        print("Mirror and HDR defaults, handoff, restart, per-display memory and bounded retries passed.")
    }
}
