import SwiftUI
import WebKit

@main
struct WebClockApp: App {
    var body: some Scene {
        WindowGroup { ClockView() }
    }
}

struct ClockView: UIViewRepresentable {
    func makeCoordinator() -> Coordinator { Coordinator() }

    func makeUIView(context: Context) -> WKWebView {
        let config = WKWebViewConfiguration()
        config.websiteDataStore = .nonPersistent()
        config.userContentController.add(context.coordinator, name: "WC")
        let web = WKWebView(frame: .zero, configuration: config)
        web.navigationDelegate = context.coordinator
        web.uiDelegate = context.coordinator
        context.coordinator.web = web
        web.isOpaque = false
        web.backgroundColor = .systemBackground
        if let entry = Bundle.main.url(forResource: "index", withExtension: "html", subdirectory: "ui") {
            context.coordinator.entry = entry
            web.loadFileURL(entry, allowingReadAccessTo: entry.deletingLastPathComponent())
        }
        return web
    }

    func updateUIView(_ web: WKWebView, context: Context) {}
    static func dismantleUIView(_ uiView: WKWebView, coordinator: Coordinator) {
        coordinator.cancelDeskPairing()
        uiView.configuration.userContentController.removeScriptMessageHandler(forName: "WC")
    }

    @MainActor
    final class Coordinator: NSObject, WKNavigationDelegate, WKUIDelegate, WKScriptMessageHandler {
        weak var web: WKWebView?
        var entry: URL?
        private var deskPairing: DeskPairing?
        private var alarmLink: DeskAlarmBluetooth?
        private let serverPages: Set<String> = [
            "https://github.com/kcayut/webclock/releases/latest",
            "https://github.com/kcayut/webclock/blob/main/doc/development/source-installation.md#source-install",
            "http://192.168.4.1/webclock-pair"
        ]

        override init() {
            super.init()
            NotificationCenter.default.addObserver(self, selector: #selector(resume),
                name: UIApplication.didBecomeActiveNotification, object: nil)
            NotificationCenter.default.addObserver(self, selector: #selector(resume),
                name: UIApplication.significantTimeChangeNotification, object: nil)
            NotificationCenter.default.addObserver(self, selector: #selector(appDidEnterBackground),
                name: UIApplication.didEnterBackgroundNotification, object: nil)
        }

        @objc private func resume() {
            web?.evaluateJavaScript("window.clockResume?.()")
        }

        func cancelDeskPairing() { deskPairing?.cancel(); alarmLink?.cancel() }

        @objc private func appDidEnterBackground(_ notification: Notification) { cancelDeskPairing() }

        func webView(_ webView: WKWebView, requestMediaCapturePermissionFor origin: WKSecurityOrigin,
                     initiatedByFrame frame: WKFrameInfo, type: WKMediaCaptureType,
                     decisionHandler: @escaping (WKPermissionDecision) -> Void) {
            decisionHandler(.deny)
        }

        func webView(_ webView: WKWebView, decidePolicyFor action: WKNavigationAction,
                     decisionHandler: @escaping (WKNavigationActionPolicy) -> Void) {
            if action.navigationType == .linkActivated, action.sourceFrame.isMainFrame,
               let url = action.request.url, serverPages.contains(url.absoluteString) {
                decisionHandler(.cancel)
                UIApplication.shared.open(url)
                return
            }
            let sameEntry = action.targetFrame?.isMainFrame == true && action.request.url == entry
            decisionHandler(sameEntry ? .allow : .cancel)
        }

        func userContentController(_ controller: WKUserContentController, didReceive message: WKScriptMessage) {
            guard message.frameInfo.isMainFrame, message.frameInfo.request.url == entry, let body = message.body as? String,
                  let data = body.data(using: .utf8), data.count <= 8_000_000,
                  let input = (try? JSONSerialization.jsonObject(with: data)) as? [String: Any],
                  let id = input["id"] as? Int else { return }
            Task {
                let response: [String: Any]
                do {
                    if let op = input["op"] as? String, ["scanDeskPairing", "scanDeskSettings"].contains(op),
                       data.count > 2048 {
                        throw DeskPairingFailure.unavailable
                    }
                    response = ["ok": true, "result": try await perform(input)]
                }
                catch let error as ClockFailure { response = ["ok": false, "status": error.status, "code": error.code] }
                catch let error as DeskPairingFailure { response = ["ok": false, "code": error.rawValue] }
                catch { response = ["ok": false, "code": "storage"] }
                web?.callAsyncJavaScript("window.clockReply(id, response)",
                    arguments: ["id": id, "response": response], in: nil, in: .page, completionHandler: nil)
            }
        }

        private func requestDeskAlarm(_ input: [String: Any]) async throws -> [String: Any] {
            guard deskPairing == nil, alarmLink == nil else { throw DeskPairingFailure.unavailable }
            guard let name = input["name"] as? String, let command = input["command"] as? [String: Any],
                  let op = command["op"] as? String, ["list", "set", "resolve", "unlink"].contains(op),
                  let request = try? JSONSerialization.data(withJSONObject: command), request.count <= 512 else {
                throw ClockFailure(code: "desk_alarm_invalid")
            }
            guard let entry = try DeskAlarmKeys.list().first(where: { $0.name == name }),
                  entry.key.count == 32, entry.name == DeskAlarmProtocol.name(for: entry.key),
                  !entry.pending || op == "list" else { throw ClockFailure(code: "desk_alarm_key") }
            let link = DeskAlarmBluetooth(entry: entry, request: request)
            alarmLink = link
            defer { alarmLink = nil }
            let result = try await link.run()
            if result["status"] as? String == "ok" {
                if op == "list", entry.pending, result["linked"] is Bool,
                   (result["slots"] as? [[String: Any]])?.count == 8 { try DeskAlarmKeys.confirm(name) }
                if op == "unlink" { try DeskAlarmKeys.remove(name) }
            }
            return result
        }

        private func perform(_ input: [String: Any]) async throws -> Any {
            switch input["op"] as? String {
            case "appearance":
                return ["language": MobileLanguage.selected,
                        "textScale": UIFontMetrics.default.scaledValue(for: 16, compatibleWith: web?.traitCollection) / 16]
            case "load":
                guard let data = try PhoneJournal.read() else { return NSNull() }
                return try JSONSerialization.jsonObject(with: data)
            case "save":
                guard let state = input["state"] as? [String: Any], JSONSerialization.isValidJSONObject(state)
                else { throw ClockFailure(code: "invalid") }
                let data = try JSONSerialization.data(withJSONObject: state)
                guard try JSONDecoder().decode(PhoneJournal.self, from: data).valid else { throw ClockFailure(code: "invalid") }
                try data.write(to: PhoneJournal.url(), options: [.atomic, .completeFileProtectionUntilFirstUserAuthentication])
                if input["arm"] as? Bool == true {
                    let background = UIApplication.shared.beginBackgroundTask(withName: "Update WebClock alarm")
                    defer { if background != .invalid { UIApplication.shared.endBackgroundTask(background) } }
                    return (try? await PhoneWake.status()) ?? ["permission": "failed", "items": [:]]
                }
                return NSNull()
            case "alarms":
                return try await PhoneWake.status()
            case "authorize":
                return try await PhoneWake.status(ask: true)
            case "clock":
                return ClockStamp.now().reply
            case "deskAlarmKeys":
                return try DeskAlarmKeys.list().map(\.publicValue)
            case "deskAlarmForget":
                guard deskPairing == nil, alarmLink == nil, let name = input["name"] as? String else {
                    throw DeskPairingFailure.unavailable
                }
                try DeskAlarmKeys.remove(name)
                return NSNull()
            case "deskAlarm":
                return try await requestDeskAlarm(input)
            case "scanLocalServer":
                guard deskPairing == nil, alarmLink == nil, let presenter = web?.window?.rootViewController else {
                    throw DeskPairingFailure.unavailable
                }
                let scanner = DeskPairing()
                deskPairing = scanner
                defer { deskPairing = nil }
                let raw = try await scanner.run(from: presenter)
                return ["url": try ClockServer.localProfile(raw)["url"] ?? "", "value": raw]
            case "scanDeskSettings":
                guard deskPairing == nil, alarmLink == nil, let presenter = web?.window?.rootViewController else {
                    throw DeskPairingFailure.unavailable
                }
                let pairing = DeskPairing(settings: try DeskBluetoothSettings(input, pairing: false))
                deskPairing = pairing
                defer { deskPairing = nil }
                _ = try await pairing.run(from: presenter)
                return [String: Any]()
            case "scanDeskPairing":
                let details = try DeskPairingInvite(value: input["value"], expires: input["expires"])
                guard deskPairing == nil, alarmLink == nil, let scope = input["scope"] as? [String: Any],
                      let presenter = web?.window?.rootViewController else { throw DeskPairingFailure.unavailable }
                let ca = try ClockServer.deskPairingCA(scope, url: details.url)
                let invite = try DeskPairingInvite(value: input["value"], expires: input["expires"], ca: ca)
                let scopeIsCurrent = { ClockServer.matchesPairingProfile(scope, url: invite.url) }
                guard scopeIsCurrent() else { throw DeskPairingFailure.unavailable }
                let settings = try DeskBluetoothSettings(input, pairing: true)
                let pairing = DeskPairing(invite: invite, settings: settings, scopeIsCurrent: scopeIsCurrent)
                deskPairing = pairing
                defer { deskPairing = nil }
                _ = try await pairing.run(from: presenter)
                return [String: Any]()
            case "copyDeskPairing":
                guard let value = input["value"] as? String, !value.isEmpty, value.utf8.count <= 600,
                      let expires = input["expires"] as? Double else { throw ClockFailure(code: "invalid") }
                let deadline = min(Date(timeIntervalSince1970: expires / 1000), Date().addingTimeInterval(600))
                guard deadline > Date() else { throw ClockFailure(code: "invalid") }
                UIPasteboard.general.setItems([["public.utf8-plain-text": value]], options: [
                    .localOnly: true, .expirationDate: deadline
                ])
                return NSNull()
            case "link":
                cancelDeskPairing()
                return try await ClockServer.connect(input)
            case "unlink":
                cancelDeskPairing()
                try await ClockServer.unlink(input)
                return NSNull()
            case "api":
                return try await ClockServer.request(input)
            default:
                throw ClockFailure(code: "invalid")
            }
        }
    }
}
