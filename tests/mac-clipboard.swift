import Cocoa
import ImageIO
import Darwin

@main
struct ClipboardTests {
    static func main() throws {
        let suite = "MonitorInputClipboard." + UUID().uuidString
        let defaults = UserDefaults(suiteName: suite)!
        defer { defaults.removePersistentDomain(forName: suite) }
        let prefs = ClipboardPreferences(defaults: defaults)
        precondition(!prefs.authorized("peer") && prefs.limitMB == 30)
        prefs.setEnabled(true, binding: "", online: true)
        prefs.setEnabled(true, binding: "peer", online: false)
        precondition(!prefs.authorized("peer"))
        prefs.setEnabled(true, binding: "peer", online: true)
        prefs.limitMB = 10
        prefs.limitMB = 100
        let restart = ClipboardPreferences(defaults: defaults)
        precondition(restart.authorized("peer") && restart.limitMB == 10)
        precondition(!restart.authorized("replacement") && !restart.authorized("peer"))
        restart.setEnabled(true, binding: "peer", online: true)
        restart.setEnabled(false, binding: "peer", online: false)
        precondition(!restart.authorized("peer"))
        defaults.set("peer", forKey: "ImageClipboard.AuthorizedPeer")
        precondition(prefs.mask("peer") == 1)
        prefs.setEnabled(true, binding: "peer", online: false, for: .files)
        precondition(prefs.mask("peer") == 1)
        prefs.setEnabled(true, binding: "peer", online: true, for: .text)
        prefs.setEnabled(true, binding: "peer", online: true, for: .files)
        precondition(ClipboardPreferences(defaults: defaults).mask("peer") == 7)
        prefs.setEnabled(false, binding: "peer", online: false, for: .text)
        precondition(prefs.mask("peer") == 5)
        precondition(prefs.mask("other") == 0 && prefs.mask("peer") == 0)

        precondition(ImageClipboard.validSize(width: 8_000, height: 4_000))
        precondition(!ImageClipboard.validSize(width: 8_001, height: 4_000))
        precondition(!ImageClipboard.validSize(width: 16_385, height: 1))
        precondition(!ImageClipboard.validSize(width: Int.max, height: Int.max))
        let context = CGContext(data: nil, width: 5, height: 3, bitsPerComponent: 8, bytesPerRow: 0,
                                space: CGColorSpaceCreateDeviceRGB(),
                                bitmapInfo: CGImageAlphaInfo.premultipliedLast.rawValue)!
        context.setFillColor(red: 1, green: 0.5, blue: 0, alpha: 0.4)
        context.fill(CGRect(x: 0, y: 0, width: 5, height: 3))
        let rep = NSBitmapImageRep(cgImage: context.makeImage()!)
        let tiff = rep.representation(using: .tiff, properties: [:])!
        let limit = 10 * 1024 * 1024
        guard case .send(let png) = ImageClipboard.outgoing(tiff, limit: limit),
              case .tooLarge = ImageClipboard.outgoing(png, limit: 1),
              case .ignore = ImageClipboard.outgoing(Data("abc".utf8), limit: limit),
              let decoded = ImageClipboard.incoming(png) else { fatalError("Codec round-trip failed") }
        precondition(ImageClipboard.incoming(tiff) == nil)
        precondition(ImageClipboard.incoming(Data(png.prefix(12))) == nil)
        for data in [decoded.png, decoded.tiff] {
            let bitmap = NSBitmapImageRep(data: data)!
            precondition(bitmap.pixelsWide == 5 && bitmap.pixelsHigh == 3 && bitmap.hasAlpha)
        }

        // Raw 3x2 RGBA with two IDAT chunks and an ancillary tEXt chunk.
        // Identical compressed bytes prove that neither direction recompresses.
        let annotated = Data(base64Encoded: "iVBORw0KGgoAAAANSUhEUgAAAAMAAAACCAYAAACddGYaAAAAGHRFWHRzb3VyY2UAcHJpdmF0ZS10ZXN0LXRleHThcNZIAAAACElEQVR4AQEaAOX/AOqLb6kAAAAdSURBVP88AP8AAP9/AAAAAAD/PAD/AAD/fwAAAABwWgdxuwJfYgAAAABJRU5ErkJggg==")!
        let stripped = Data(base64Encoded: "iVBORw0KGgoAAAANSUhEUgAAAAMAAAACCAYAAACddGYaAAAACElEQVR4AQEaAOX/AOqLb6kAAAAdSURBVP88AP8AAP9/AAAAAAD/PAD/AAD/fwAAAABwWgdxuwJfYgAAAABJRU5ErkJggg==")!
        guard case .send(let clean) = ImageClipboard.outgoing(annotated, limit: limit),
              clean == stripped, let received = ImageClipboard.incoming(annotated),
              received.png == stripped, NSBitmapImageRep(data: received.tiff)?.hasAlpha == true
        else { fatalError("Screenshot metadata or compressed pixels changed unexpectedly") }

        // Never use the general pasteboard, even on CI.
        let board = NSPasteboard.withUniqueName()
        defer { board.releaseGlobally() }
        func copy(_ image: Data, type: NSPasteboard.PasteboardType = .png,
                  extra: NSPasteboard.PasteboardType? = nil) {
            let item = NSPasteboardItem()
            precondition(item.setData(image, forType: type))
            if let extra { precondition(item.setData(Data("skip".utf8), forType: extra)) }
            board.clearContents()
            precondition(board.writeObjects([item]))
        }
        copy(png)
        let images = ImageClipboard(board)
        func firstBytes(_ source: ImageClipboard, _ sequence: UInt64) -> Data? {
            guard case .image(let data, _) = source.snapshot(sequence) else { return nil }
            return data
        }
        precondition(images.poll() == nil)
        precondition(firstBytes(images, images.sequence) == nil)
        copy(tiff, type: .tiff)
        let first = images.poll()!
        precondition(firstBytes(images, first) == tiff && images.poll() == nil)
        board.clearContents()
        precondition(board.setString("keep", forType: .string))
        precondition(images.poll() == nil && firstBytes(images, first) == nil)
        precondition(!images.commit(decoded, expected: first, authorized: { true }))
        precondition(!images.commit(decoded, expected: images.sequence, authorized: { false }))
        precondition(board.string(forType: .string) == "keep")
        for type in [NSPasteboard.PasteboardType.fileURL, .init("org.nspasteboard.ConcealedType"),
                     .init("org.nspasteboard.TransientType"), .init("org.nspasteboard.AutoGeneratedType"),
                     .init("com.apple.pasteboard.promised-file-url"), .init("com.apple.is-remote-clipboard"),
                     ImageClipboard.marker] {
            copy(png, extra: type)
            precondition(images.poll() == nil && firstBytes(images, images.sequence) == nil)
        }

        // Single-item alternatives are allowed. Never combine different
        // pasteboard items or send one picture out of a mixed selection.
        let broken = NSPasteboardItem()
        precondition(broken.setData(Data("bad".utf8), forType: .png))
        precondition(broken.setData(tiff, forType: .tiff))
        board.clearContents()
        precondition(board.writeObjects([broken]))
        let fallback = images.poll()!
        var reads = 0
        let alternate = ImageClipboard.readOutgoing(limit: limit, pause: { _ in fatalError("Unexpected wait") }) {
            reads += 1
            return images.snapshot(fallback, from: $0)
        }
        guard case .send(let converted) = alternate, ImageClipboard.incoming(converted) != nil,
              reads == 2, images.stillEligible(fallback) else { fatalError("TIFF fallback failed") }

        let one = NSPasteboardItem(), two = NSPasteboardItem()
        precondition(one.setData(png, forType: .png) && two.setString("skip", forType: .string))
        board.clearContents()
        precondition(board.writeObjects([one, two]))
        if let mixed = images.poll() {
            guard case .cancelled = images.snapshot(mixed), !images.stillEligible(mixed)
            else { fatalError("Accepted a mixed selection") }
        }

        board.clearContents()
        precondition(images.poll() == nil)
        precondition(board.setData(png, forType: .png))
        let late = images.poll()!
        var pauses = 0
        let delayed = ImageClipboard.readOutgoing(limit: limit, pause: { _ in pauses += 1 }) { index in
            if pauses < 2 { return .pending }
            return images.snapshot(late, from: index)
        }
        guard case .send = delayed, pauses == 2, images.poll() == nil else { fatalError("Missed delayed data") }

        pauses = 0
        let missing = ImageClipboard.readOutgoing(limit: limit, pause: { _ in pauses += 1 }) { _ in .pending }
        guard case .unreadable = missing, pauses == 3 else { fatalError("Unbounded retry") }
        images.markReadFailure(late)
        precondition(images.readFailed)
        let superseded = ImageClipboard.readOutgoing(limit: limit, pause: { _ in copy(tiff, type: .tiff) }) { index in
            if images.sequence == late { return .pending }
            return images.snapshot(late, from: index)
        }
        guard case .ignore = superseded, !images.stillEligible(late) else { fatalError("Replayed old data") }
        precondition(images.poll() != nil && !images.readFailed)

        copy(png)
        let second = images.poll()!
        precondition(firstBytes(images, second) == png)
        let reconnected = ImageClipboard(board)
        precondition(reconnected.poll() == nil && firstBytes(reconnected, second) == nil)
        precondition(reconnected.commit(decoded, expected: second, authorized: { true }))
        precondition(board.data(forType: .png) == decoded.png && board.data(forType: .tiff) == decoded.tiff)
        precondition(board.data(forType: ImageClipboard.marker) == Data([1]) && NSImage(pasteboard: board) != nil)
        precondition(reconnected.poll() == nil && firstBytes(reconnected, reconnected.sequence) == nil)

        // Cross the fingerprint strip boundary. Simulate utilities repeatedly
        // republishing the pixels in another format with the marker removed.
        let pixels = CGContext(data: nil, width: 1024, height: 513, bitsPerComponent: 8, bytesPerRow: 0,
                               space: CGColorSpace(name: CGColorSpace.sRGB)!,
                               bitmapInfo: CGImageAlphaInfo.premultipliedLast.rawValue)!
        pixels.setFillColor(red: 1, green: 0, blue: 0, alpha: 1)
        pixels.fill(CGRect(x: 0, y: 0, width: 1024, height: 513))
        func bitmap() -> Data {
            NSBitmapImageRep(cgImage: pixels.makeImage()!).representation(using: .png, properties: [:])!
        }
        let screenshot = ImageClipboard.incoming(bitmap())!
        let echo = ImageClipboard(board)
        precondition(!echo.commit(screenshot, expected: echo.sequence, authorized: { false }))
        precondition(echo.receivedFingerprints().isEmpty)
        precondition(echo.commit(screenshot, expected: echo.sequence, authorized: { true }))
        let fingerprints = echo.receivedFingerprints()
        precondition(fingerprints.count == 1)
        for type in [NSPasteboard.PasteboardType.tiff, .png, .tiff] {
            copy(type == .png ? screenshot.png : screenshot.tiff, type: type)
            let id = echo.poll()!
            let resend = ImageClipboard.readOutgoing(limit: limit, received: fingerprints,
                                                     pause: { _ in fatalError("Unexpected echo retry") }) {
                echo.snapshot(id, from: $0)
            }
            guard case .echo = resend else { fatalError("Re-encoded image echoed") }
        }
        pixels.setFillColor(red: 0, green: 0, blue: 1, alpha: 1)
        pixels.fill(CGRect(x: 0, y: 0, width: 1, height: 1))
        guard case .send = ImageClipboard.outgoing(bitmap(), limit: limit, received: fingerprints)
        else { fatalError("Suppressed a different image") }
        precondition(ImageClipboard(board).receivedFingerprints().isEmpty)
        let expired = echo.receivedFingerprints(now: ProcessInfo.processInfo.systemUptime + 4)
        guard expired.isEmpty, case .send = ImageClipboard.outgoing(screenshot.tiff, limit: limit, received: expired)
        else { fatalError("Echo window did not expire") }

        // URL metadata only. These references are synthetic and never opened.
        let temp = "file:///private/var/folders/ab/test/T/com.tencent.inputmethod.wetype/photo.PNG"
        for url in [temp, "file:///tmp/WeType/cache/pic.jpg",
                    "file:///Users/example/Library/Containers/com.tencent.inputmethod.wetype/Data/tmp/screen.tiff"] {
            precondition(ImageClipboard.isWeTypeImageURL(url))
        }
        for url in ["file:///Users/example/Desktop/WeType/photo.png", "file:///tmp/WeType2/photo.png",
                    "file:///tmp/WeType/photo.txt", "file:///tmp/WeType/%2e%2e/photo.png",
                    "file:///tmp/WeType/a%2fb.png", "file://server/tmp/WeType/photo.png",
                    "https://example.org/tmp/WeType/photo.png", temp + "?query", temp + "#tag"] {
            precondition(!ImageClipboard.isWeTypeImageURL(url))
        }
        let file = Data(temp.utf8)
        copy(file, type: .fileURL, extra: .string)
        precondition(!echo.mayRepair(previous: echo.sequence - 1, current: echo.sequence))
        copy(file, type: .fileURL)
        let replaced = echo.sequence
        precondition(!echo.mayRepair(previous: replaced, current: replaced))
        precondition(!echo.mayRepair(previous: replaced - 4, current: replaced))
        precondition(echo.mayRepair(previous: replaced - 3, current: replaced))
        board.clearContents()
        precondition(board.setString("newer", forType: .string))
        precondition(!echo.commit(decoded, expected: replaced, authorized: { true }))
        precondition(board.string(forType: .string) == "newer")
        copy(file, type: .fileURL)
        precondition(echo.mayRepair(previous: echo.sequence - 1, current: echo.sequence))
        precondition(echo.commit(decoded, expected: echo.sequence, authorized: { true }))
        precondition(board.data(forType: .png) == decoded.png && board.data(forType: .tiff) == decoded.tiff)
        precondition(board.data(forType: ImageClipboard.marker) == Data([1]) && echo.poll() == nil)
        try testChatImages(png: png, tiff: tiff, limit: limit)
        try testContent(board, png: png)
        print("Private pasteboard, images, text, files, consent, cache and replacement checks passed.")
    }

    private static func testChatImages(png: Data, tiff: Data, limit: Int) throws {
        let board = NSPasteboard.withUniqueName()
        defer { board.releaseGlobally() }
        let chat = ImageClipboard(board, enabled: 7, isChatActive: { true })
        let images = ImageClipboard(board, enabled: 1, isChatActive: { true })
        let noImages = ImageClipboard(board, enabled: 6, isChatActive: { true })
        let finder = ImageClipboard(board, enabled: 7)
        let path = "/tmp/MI-chat-\(UUID().uuidString).png"
        let url = "file://" + path
        func publish(_ items: NSPasteboardItem...) {
            board.clearContents()
            precondition(board.writeObjects(items))
        }
        func reference(_ value: String) -> NSPasteboardItem {
            let item = NSPasteboardItem()
            precondition(item.setString(value, forType: .fileURL))
            return item
        }
        func mixed(_ value: String, bytes: Data) -> NSPasteboardItem {
            let item = reference(value)
            precondition(item.setData(bytes, forType: .png))
            precondition(item.setString("never send a path", forType: .string))
            return item
        }
        func verifyImage(_ source: ImageClipboard, bytes: Data, afterPoll: () -> Void = {}) {
            guard let seq = source.poll(), source.announcedKind == .image
            else { fatalError("Chat image was not identified as an image") }
            afterPoll()
            guard case .image(let data, _) = source.snapshot(seq), data == bytes,
                  source.fileSnapshot(seq) == nil, source.textSnapshot(seq) == nil,
                  case .send(let converted) = ImageClipboard.readOutgoing(limit: limit,
                      pause: { _ in fatalError("Unexpected image retry") },
                      snapshot: { source.snapshot(seq, from: $0) }),
                  ImageClipboard.incoming(converted) != nil, source.stillEligible(seq),
                  source.poll() == nil else { fatalError("Chat image was not delivered as pixels") }
        }

        // The advertised file does not exist. Both the file and text
        // representations must be ignored when copying the chat image.
        var chatActive = true
        let switching = ImageClipboard(board, enabled: 7, isChatActive: { chatActive })
        publish(mixed(url, bytes: png))
        verifyImage(chat, bytes: png)
        verifyImage(images, bytes: png)
        verifyImage(switching, bytes: png) { chatActive = false }
        precondition(noImages.poll() == nil)
        let selected = finder.poll()!
        precondition(finder.announcedKind == .files && finder.fileSnapshot(selected)?.first?.path == path)
        publish(mixed(url, bytes: png))
        let fileCopy = switching.poll()!
        chatActive = true
        precondition(switching.announcedKind == .files && switching.fileSnapshot(fileCopy)?.first?.path == path)
        let tagged = mixed(url, bytes: png)
        precondition(tagged.setData(Data([1]), forType: .init("com.tencent.xinWeChat.message")))
        publish(tagged)
        verifyImage(finder, bytes: png)
        publish(mixed("invalid reference", bytes: png))
        verifyImage(chat, bytes: png)

        // AppKit only permits the legacy filenames representation on the
        // pasteboard itself. Exercise that combination at classification,
        // then pass the equivalent modern item through the full pipeline.
        let legacy: [NSPasteboard.PasteboardType] = [.init("NSFilenamesPboardType"), .tiff]
        precondition(chat.classify(legacy) == .image && switching.classify(legacy) == nil)
        let tiffItem = reference(url)
        precondition(tiffItem.setData(tiff, forType: .tiff))
        publish(tiffItem)
        verifyImage(chat, bytes: tiff)
        precondition(noImages.poll() == nil)

        publish(mixed(url, bytes: Data("bad".utf8)))
        let broken = chat.poll()!
        let result = ImageClipboard.readOutgoing(limit: limit, pause: { _ in }) {
            chat.snapshot(broken, from: $0)
        }
        guard case .unreadable = result, chat.textSnapshot(broken) == nil, chat.fileSnapshot(broken) == nil
        else { fatalError("Invalid chat image fell back to another representation") }

        for type in [ImageClipboard.marker, .init("org.nspasteboard.ConcealedType"),
                     .init("org.nspasteboard.TransientType"), .init("com.apple.is-remote-clipboard"),
                     .init("com.apple.pasteboard.promised-file-url"), .init("com.logitech.flow")] {
            let item = mixed(url, bytes: png)
            precondition(item.setData(Data([1]), forType: type))
            publish(item)
            precondition(chat.poll() == nil)
        }
        publish(reference(url + ".txt"))
        let file = chat.poll()!
        precondition(chat.announcedKind == .files && chat.fileSnapshot(file)?.first?.path == path + ".txt")

        // Multiple items cannot be flattened to a single chat preview.
        let text = NSPasteboardItem()
        precondition(text.setString("second item", forType: .string))
        for second in [text, mixed(url + ".png", bytes: png)] {
            publish(mixed(url, bytes: png), second)
            if let seq = chat.poll() {
                guard case .cancelled = chat.snapshot(seq), !chat.stillEligible(seq)
                else { fatalError("Exported part of a multiple selection as an image") }
                if let urls = chat.fileSnapshot(seq) { precondition(urls.count == 2) }
            }
        }

        let mime = reference("invalid reference")
        precondition(mime.setData(png, forType: .init("public.image")))
        publish(mime)
        verifyImage(chat, bytes: png)
        precondition(chat.classify([.fileURL, .init("image/png")]) == .image)

        // A single temporary chat image without inline data needs both
        // grants. It is decoded as pixels and never sent as a path.
        let fm = FileManager.default
        let temp = fm.temporaryDirectory.appendingPathComponent("MI-chat-\(UUID().uuidString)", isDirectory: true)
        try fm.createDirectory(at: temp, withIntermediateDirectories: false)
        defer { try? fm.removeItem(at: temp) }
        // A local WeChat document with a thumbnail is still a file. A
        // disabled file grant must not leak even its preview as an image.
        let report = temp.appendingPathComponent("测试 报告.txt")
        let contents = Data("document, not its preview".utf8)
        try contents.write(to: report)
        let localhost = "file://localhost" + report.path
        for raw in [localhost, report.absoluteString, report.path] {
            publish(mixed(raw, bytes: png))
            guard let copy = chat.poll(), chat.announcedKind == .files,
                  images.poll() == nil, noImages.poll() != nil,
                  let files = chat.fileSnapshot(copy), files.count == 1,
                  files[0].lastPathComponent == report.lastPathComponent,
                  chat.textSnapshot(copy) == nil, chat.stillEligible(copy, kind: .files)
            else { fatalError("Chat document with preview was not preserved") }
            let wire = try ClipboardContent.Outgoing(files).pack(limit: limit)
            let entries = try ClipboardContent.parse(wire, limit: limit)
            precondition(entries.count == 1 && wire[entries[0].range] == contents)
        }
        if let ref = (report as NSURL).fileReferenceURL() {
            let path = ImageClipboard.pasteboardFileURL(Data(ref.absoluteString.utf8))?.path
            precondition(path.map(ClipboardContent.localPath) == ClipboardContent.localPath(report.path))
        }
        for raw in ["file://server/tmp/a.txt","file:///tmp/./a.txt","file:///tmp/%2e%2e/a.txt",
                    "file:///tmp/x%2Fy.txt", "file:///tmp/a%00.txt", "file:///tmp/a.txt#b",
                    "/tmp/../a.txt", "//server/tmp/a.txt", "file:///.file/id=bad", "relative.txt"] {
            precondition(ImageClipboard.pasteboardFileURL(Data(raw.utf8)) == nil)
        }
        publish(mixed(report.absoluteString, bytes: png), mixed(url + ".txt", bytes: png))
        let many = chat.poll()!
        precondition(chat.announcedKind == .files && chat.fileSnapshot(many)?.count == 2)
        publish(reference(report.absoluteString), reference("file://host/private.txt"))
        let partial = chat.poll()!
        precondition(chat.fileSnapshot(partial) == nil && chat.fileSnapshot(many) == nil)
        let ordinary = NSPasteboardItem()
        precondition(ordinary.setString(report.absoluteString, forType: .string))
        publish(ordinary)
        let plain = chat.poll()!
        precondition(chat.announcedKind == .text && chat.fileSnapshot(plain) == nil)

        // Publish a legacy board-level list. AppKit may also synthesize
        // modern file URLs. Either route must retain the whole selection.
        let secondReport = temp.appendingPathComponent("第二份.pdf")
        try contents.write(to: secondReport)
        let names = NSPasteboard.PasteboardType("NSFilenamesPboardType")
        board.declareTypes([names], owner: nil)
        let legacySelection = [report.path, secondReport.path]
        precondition(board.setPropertyList(legacySelection, forType: names))
        guard let legacyCopy = chat.poll(), let documents = chat.fileSnapshot(legacyCopy),
              documents.map({ ClipboardContent.localPath($0.path) }) == legacySelection.map(ClipboardContent.localPath)
        else { fatalError("Legacy file list lost a document") }

        let photo = temp.appendingPathComponent("图片.png")
        try png.write(to: photo)
        for value in [photo.absoluteString, photo.absoluteString.replacingOccurrences(of: "file:///", with: "file://localhost/")] {
            publish(reference(value))
            guard let seq = chat.poll(), chat.announcedKind == .image,
                  images.poll() == nil, noImages.poll() == nil,
                  case .send(let converted) = ImageClipboard.readOutgoing(limit: limit,
                      snapshot: { chat.snapshot(seq, from: $0) }),
                  ImageClipboard.incoming(converted) != nil, chat.stillEligible(seq)
            else { fatalError("Chat image URL was not decoded under both grants") }
        }
        let alias = temp.appendingPathComponent("link.png")
        try fm.createSymbolicLink(at: alias, withDestinationURL: photo)
        publish(reference(alias.absoluteString))
        let unsafe = chat.poll()!
        guard case .unreadable = ImageClipboard.readOutgoing(limit: limit,
            snapshot: { chat.snapshot(unsafe, from: $0) })
        else { fatalError("Followed a chat symlink") }
        let garbage = temp.appendingPathComponent("invalid.png")
        try Data("not a picture".utf8).write(to: garbage)
        publish(reference(garbage.absoluteString))
        let bad = chat.poll()!
        guard case .unreadable = ImageClipboard.readOutgoing(limit: limit,
            snapshot: { chat.snapshot(bad, from: $0) })
        else { fatalError("Sent invalid local picture") }

        // With file sync enabled, a competing WeType reference must not
        // queue an unsupported-file notification or disable image repair.
        publish(reference("file:///tmp/WeType/cache/photo.png"))
        let replacement = chat.sequence
        precondition(chat.poll() == nil && finder.poll() == nil)
        precondition(chat.mayRepair(previous: replacement - 1, current: replacement))
        print("WeChat inline images, URL-only pictures, Finder preservation, opt-outs, stale copies and WeType filtering passed.")
    }

    static func testContent(_ board: NSPasteboard, png: Data) throws {
        func verify<T>(_ step: String, _ operation: () throws -> T) -> T {
            do { return try operation() }
            catch { fatalError("Clipboard test \(step) failed: \(error)") }
        }
        let plain = ImageClipboard(board, enabled: 2)
        let all = ImageClipboard(board, enabled: 7)
        let item = NSPasteboardItem()
        precondition(item.setData(png, forType: .png) && item.setString("no fallback", forType: .string))
        board.clearContents()
        precondition(board.writeObjects([item]))
        precondition(plain.poll() == nil && all.poll() != nil && all.announcedKind == .image)
        let secret = NSPasteboardItem()
        precondition(secret.setString("skip", forType: .string))
        precondition(secret.setData(Data([1]), forType: .init("org.nspasteboard.ConcealedType")))
        board.clearContents()
        precondition(board.writeObjects([secret]) && all.poll() == nil)
        board.clearContents()
        precondition(board.setString("你好\r\nMac 😀\rWin", forType: .string))
        let seq = all.poll()!
        precondition(all.announcedKind == .text)
        let text = verify("text") { try ClipboardContent.text(all.textSnapshot(seq)!) }
        precondition(text == Data("你好\nMac 😀\nWin".utf8))
        for bytes in [Data(), Data([0]), Data([0xff]), Data(repeating: 1, count: 1_048_577)] {
            precondition((try? ClipboardContent.text(bytes)) == nil)
        }
        precondition(!all.commitText(text, expected: seq, authorized: { false }))
        precondition(all.commitText(text, expected: seq, authorized: { true }))
        precondition(board.string(forType: .string) == "你好\nMac 😀\nWin" && all.poll() == nil)
        precondition(board.data(forType: ImageClipboard.marker) == Data([1]))

        // Only generated files under this private temporary directory.
        let fm = FileManager.default
        let root = fm.temporaryDirectory.resolvingSymlinksInPath()
            .appendingPathComponent("MI-tests-\(UUID().uuidString)", isDirectory: true)
        try fm.createDirectory(at: root, withIntermediateDirectories: false)
        defer { try? fm.removeItem(at: root) }
        let limit = 10 * 1024 * 1024
        let report = root.appendingPathComponent("报告.txt")
        let empty = root.appendingPathComponent("empty.bin")
        let content = Data("你好\n".utf8)
        try content.write(to: report)
        try Data().write(to: empty)
        board.clearContents()
        precondition(board.writeObjects([report as NSURL, empty as NSURL]))
        precondition(plain.poll() == nil)
        let copy = all.poll()!
        precondition(all.announcedKind == .files && all.textSnapshot(copy) == nil)
        let urls = all.fileSnapshot(copy)!
        precondition(urls.map { $0.lastPathComponent } == ["报告.txt", "empty.bin"])
        precondition(ClipboardContent.localPath("/var/folders/test") == "/private/var/folders/test")
        precondition(ClipboardContent.localPath("/tmp/test") == "/private/tmp/test")
        precondition(ClipboardContent.localPath("/Users/test/link") == "/Users/test/link")
        let wire = verify("pack") { try ClipboardContent.Outgoing(urls).pack(limit: limit) }
        var expected = Data([0,0,0,2, 0,10, 0,0,0,7])
        expected.append(contentsOf: "报告.txt".utf8)
        expected.append(content)
        expected.append(contentsOf: [0,9, 0,0,0,0])
        expected.append(contentsOf: "empty.bin".utf8)
        precondition(wire == expected)
        let entries = verify("parse") { try ClipboardContent.parse(wire, limit: limit) }
        precondition(entries.count == 2 && wire[entries[0].range] == content && entries[1].range.isEmpty)
        for bad in [Data(), Data(wire.dropLast()), wire + Data([10]), Data([0,0,0,33])] {
            precondition((try? ClipboardContent.parse(bad, limit: limit)) == nil)
        }
        for name in ["", ".", "..", "x.", "x ", "a/b", "b\\a", "x:y", "nul.txt", "con", "COM1.png",
                     "test.lnk", "link.URL", "a.webloc", String(repeating: "字", count: 81)] {
            precondition(!ClipboardContent.validName(name))
        }
        for raw in ["file://server/x.txt", "file:///tmp/WeType/a.txt", "file:///tmp/LogiOptionsPlus/b.txt",
                    "file:///tmp/../a.txt", "file:///tmp/abc%2ftest", "https://example.org/a.txt"] {
            precondition(ClipboardContent.fileURL(Data(raw.utf8)) == nil)
        }
        let alias = root.appendingPathComponent("alias")
        try fm.createSymbolicLink(at: alias, withDestinationURL: report)
        precondition((try? ClipboardContent.Outgoing([alias]).pack(limit: limit)) == nil)
        precondition((try? ClipboardContent.Outgoing([root]).pack(limit: limit)) == nil)
        precondition((try? ClipboardContent.Outgoing([report, report]).pack(limit: limit)) == nil)
        precondition((try? ClipboardContent.Outgoing(urls).pack(limit: wire.count - 1)) == nil)
        precondition((try? ClipboardContent.Outgoing(urls, current: { false })) == nil)

        let cache = ClipboardCache(parent: root)
        let batch = verify("receive") { try cache.receive(wire, limit: limit) }
        precondition(batch.urls.count == 2)
        precondition((try? Data(contentsOf: batch.urls[0])) == content)
        precondition((try? Data(contentsOf: batch.urls[1])) == Data())
        for url in batch.urls {
            var info = stat()
            precondition(lstat(url.path, &info) == 0 && info.st_mode & 0o177 == 0)
            precondition(getxattr(url.path, "com.apple.quarantine", nil, 0, 0, 0) > 0)
            precondition(ClipboardContent.fileURL(Data(url.absoluteString.utf8)) == nil)
        }
        precondition(!plain.commitFiles(batch, expected: copy, authorized: { true }))
        precondition(all.commitFiles(batch, expected: copy, authorized: { true }))
        precondition(all.poll() == nil)
        let pasted = board.readObjects(forClasses: [NSURL.self], options: [.urlReadingFileURLsOnly: true])
        precondition((pasted as? [URL])?.map { $0.path } == batch.urls.map { $0.path })
        precondition(board.pasteboardItems!.allSatisfy { $0.types.contains(ImageClipboard.marker) })
        let aborted = verify("receive second batch") { try cache.receive(wire, limit: limit) }
        cache.discard(aborted)
        precondition(!fm.fileExists(atPath: aborted.urls[0].path))
        cache.cleanup()
        precondition(fm.fileExists(atPath: batch.urls[0].path))
        let unrelated = batch.urls[0].deletingLastPathComponent().appendingPathComponent("keep.txt")
        try content.write(to: unrelated)
        try content.write(to: batch.urls[1])
        cache.cleanup(now: Date().addingTimeInterval(25 * 3600))
        precondition(!fm.fileExists(atPath: batch.urls[0].path) && fm.fileExists(atPath: unrelated.path))
        precondition(fm.fileExists(atPath: batch.urls[1].path))
        try testStreaming(root: root, report: report, empty: empty, content: content)
        try testLinkedDownloads(board, root: root, limit: limit)
    }

    // Model a chat app storing the bytes once and linking them into a
    // second, human-readable folder where Finder can select the downloads.
    private static func testLinkedDownloads(_ board: NSPasteboard, root: URL, limit: Int) throws {
        let fm = FileManager.default
        let documents = root.appendingPathComponent("Library/Containers/com.tencent.xinWeChat/Data/Documents")
        let objects = documents.appendingPathComponent("storage")
        let downloads = documents.appendingPathComponent("downloads")
        try fm.createDirectory(at: objects, withIntermediateDirectories: true)
        try fm.createDirectory(at: downloads, withIntermediateDirectories: true)
        let payloads = [Data("已下载\n".utf8), Data([0, 1, 2, 3, 255])]
        let names = ["项目 简介.txt", "archive.bin"]
        let original = names.indices.map { objects.appendingPathComponent("object-\($0)") }
        let selected = names.map { downloads.appendingPathComponent($0) }
        for i in names.indices {
            try payloads[i].write(to: original[i])
            try fm.linkItem(at: original[i], to: selected[i])
            var a = stat(), b = stat()
            precondition(lstat(original[i].path, &a) == 0 && lstat(selected[i].path, &b) == 0)
            precondition(a.st_ino == b.st_ino && b.st_nlink == 2)
        }
        let finder = ImageClipboard(board, enabled: ClipboardKind.files.rawValue)
        board.clearContents()
        precondition(board.writeObjects(selected.map { $0 as NSURL }))
        guard let seq = finder.poll(), let urls = finder.fileSnapshot(seq), urls.count == 2
        else { fatalError("Finder download selection was lost") }
        let wire = try ClipboardContent.Outgoing(urls).pack(limit: limit)
        let entries = try ClipboardContent.parse(wire, limit: limit)
        precondition(entries.map { $0.name } == names)
        for i in names.indices {
            precondition(wire[entries[i].range] == payloads[i])
        }

        // Outbound read permission must not weaken cleanup on the receiver.
        let cache = ClipboardCache(parent: root)
        let batch = try cache.receive(wire, limit: limit)
        let saved = root.appendingPathComponent("saved.txt")
        try fm.linkItem(at: batch.urls[0], to: saved)
        cache.cleanup(now: Date().addingTimeInterval(25 * 3600))
        precondition((try? Data(contentsOf: saved)) == payloads[0])
        precondition(fm.fileExists(atPath: batch.urls[0].path) && !fm.fileExists(atPath: batch.urls[1].path))
        for i in names.indices {
            precondition((try? Data(contentsOf: original[i])) == payloads[i])
            precondition((try? Data(contentsOf: selected[i])) == payloads[i])
        }

        // Symlinks and Finder alias files still cannot stand in for a download.
        let symlink = root.appendingPathComponent("shortcut.txt")
        try fm.createSymbolicLink(at: symlink, withDestinationURL: selected[0])
        let bookmark = try selected[0].bookmarkData(options: .suitableForBookmarkFile,
                                                    includingResourceValuesForKeys: nil, relativeTo: nil)
        let bookmarkFile = root.appendingPathComponent("document.alias")
        try URL.writeBookmarkData(bookmark, to: bookmarkFile)
        let alias = root.appendingPathComponent("renamed.txt")
        try fm.moveItem(at: bookmarkFile, to: alias)
        for unsafe in [alias, symlink, URL(fileURLWithPath: downloads.path, isDirectory: false)] {
            do {
                _ = try ClipboardContent.Outgoing([unsafe])
                fatalError("Allowed an alias, symbolic link or directory as an outgoing file")
            } catch ClipboardContent.Failure.unsupportedFile {}
        }
        do {
            _ = try ClipboardContent.Outgoing([downloads.appendingPathComponent("missing.txt")])
            fatalError("Allowed a missing file")
        } catch ClipboardContent.Failure.missing {}
        if geteuid() != 0 {
            let denied = downloads.appendingPathComponent("denied.txt")
            try payloads[0].write(to: denied)
            precondition(chmod(denied.path, 0) == 0)
            defer { _ = chmod(denied.path, 0o600) }
            do {
                _ = try ClipboardContent.Outgoing([denied])
                fatalError("Allowed an unreadable file")
            } catch ClipboardContent.Failure.permissionDenied {}
        }

        // Substituting a different inode of the same size after selection
        // must fail even though both files are ordinary local documents.
        let pending = try ClipboardContent.Outgoing([selected[0]])
        try Data(repeating: 1, count: payloads[0].count).write(to: selected[0], options: .atomic)
        do {
            _ = try pending.pack(limit: limit)
            fatalError("Transferred a replacement for a selected file")
        } catch ClipboardContent.Failure.changed {}
        precondition((try? Data(contentsOf: original[0])) == payloads[0])
        print("Linked downloads, Finder copy, byte fidelity, alias checks and cache isolation passed.")
    }

    private static func testStreaming(root: URL, report: URL, empty: URL, content: Data) throws {
        let cache = ClipboardCache(parent: root)
        let source = try ClipboardContent.Outgoing([report, empty])
        var expected = Data([0,0,0,2, 0,10, 0,0,0,7])
        expected.append(contentsOf: "报告.txt".utf8)
        expected.append(contentsOf: [0,9, 0,0,0,0])
        expected.append(contentsOf: "empty.bin".utf8)
        precondition(source.manifest == expected && source.size == content.count)
        let tooLarge = Data([0,0,0,1, 0,1, 128,0,0,1, 97])
        for bad in [Data(), expected + Data([0]), tooLarge] {
            precondition((try? cache.begin(manifest: bad)) == nil)
        }

        let writer = try cache.begin(manifest: source.manifest)
        for pos in stride(from: 0, to: content.count, by: 3) {
            var block = Data(count: min(3, content.count - pos))
            try block.withUnsafeMutableBytes { (out: UnsafeMutableRawBufferPointer) in
                try source.read(index: 0, offset: pos, into: out)
            }
            try block.withUnsafeBytes { (bytes: UnsafeRawBufferPointer) in
                try writer.append(index: 0, offset: pos, bytes: bytes)
            }
        }
        let delivered = try writer.finish()
        precondition((try? Data(contentsOf: delivered.urls[0])) == content)
        precondition((try? Data(contentsOf: delivered.urls[1])) == Data())
        precondition((try? writer.finish()) == nil)
        cache.discard(delivered)

        let parent = root.appendingPathComponent(ClipboardContent.cacheName)
        let fm = FileManager.default
        let before = try fm.contentsOfDirectory(atPath: parent.path).sorted()
        func partial(crash: Bool) throws {
            let pending = try cache.begin(manifest: source.manifest)
            try content.prefix(2).withUnsafeBytes { (bytes: UnsafeRawBufferPointer) in
                try pending.append(index: 0, offset: 0, bytes: bytes)
                precondition((try? pending.append(index: 0, offset: 0, bytes: bytes)) == nil)
            }
            precondition((try? pending.finish()) == nil)
            if crash {
                // Simulate a stale partial directory with a persisted ledger.
                cache.cleanup(now: Date().addingTimeInterval(25 * 3600))
                let after = try fm.contentsOfDirectory(atPath: parent.path).sorted()
                precondition(before == after)
            }
        }
        for crash in [false, true] {
            try partial(crash: crash)
            let after = try fm.contentsOfDirectory(atPath: parent.path).sorted()
            precondition(before == after)
        }

        let edited = try ClipboardContent.Outgoing([report])
        try Data(repeating: 0, count: content.count).write(to: report, options: .atomic)
        precondition((try? edited.pack(limit: 1024)) == nil)
        let sparse = root.appendingPathComponent("oversize.txt")
        try Data().write(to: sparse)
        let handle = try FileHandle(forWritingTo: sparse)
        try handle.truncate(atOffset: UInt64(ClipboardContent.automaticLimit + 1))
        try handle.close()
        let large = try ClipboardContent.Outgoing([sparse, empty])
        precondition(large.manifest.count < 64 && large.size == ClipboardContent.automaticLimit + 1)
        precondition((try? large.pack(limit: ClipboardContent.automaticLimit)) == nil)
    }
}
