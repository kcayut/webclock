import Foundation
import Security

struct ClockFailure: Error {
    let code: String
    var status: Int = 0
}

private struct Link: Codable {
    let url: String
    let owner: String
    let client: String
    let token: String
    let ca: String?
    var publicProfile: [String: Any] { ["url": url, "owner": owner, "client": client, "paused": false, "local_https": ca != nil] }
}

final class NoRedirects: NSObject, URLSessionTaskDelegate {
    private let anchor: SecCertificate?

    init(anchor: SecCertificate? = nil) { self.anchor = anchor }

    func urlSession(_ session: URLSession, didReceive challenge: URLAuthenticationChallenge,
                    completionHandler: @escaping (URLSession.AuthChallengeDisposition, URLCredential?) -> Void) {
        guard let anchor, challenge.protectionSpace.authenticationMethod == NSURLAuthenticationMethodServerTrust else {
            completionHandler(.performDefaultHandling, nil)
            return
        }
        guard let trust = challenge.protectionSpace.serverTrust,
              SecTrustSetAnchorCertificates(trust, [anchor] as CFArray) == errSecSuccess,
              SecTrustSetAnchorCertificatesOnly(trust, true) == errSecSuccess,
              SecTrustEvaluateWithError(trust, nil) else {
            completionHandler(.cancelAuthenticationChallenge, nil)
            return
        }
        completionHandler(.useCredential, URLCredential(trust: trust))
    }

    func urlSession(_ session: URLSession, task: URLSessionTask, willPerformHTTPRedirection response: HTTPURLResponse,
                    newRequest request: URLRequest, completionHandler: @escaping (URLRequest?) -> Void) {
        completionHandler(nil)
    }
}

@MainActor
enum ClockServer {
    private static let mobile = "/api/v1/mobile"
    private static let key: [String: Any] = [
        kSecClass as String: kSecClassGenericPassword, kSecAttrService as String: "org.webclock.mobile", kSecAttrAccount as String: "server"
    ]
    private static let routePattern = #"^(?:/targets|/reminders|/groups/[A-Za-z0-9_-]{1,128}/invite|/devices/[A-Za-z0-9_-]{1,128}/reminders|/(alarms|devices|groups)(/[A-Za-z0-9_-]{1,128})?(/(alarm-sync|authorization|sync|deliveries))?(\?device_id=[A-Za-z0-9_-]{1,128}(&device_id=[A-Za-z0-9_-]{1,128}){0,9})?)$"#
    private static var restrictedClient: String?

    private static func journal() throws -> [String: Any]? {
        guard let data = try PhoneJournal.read() else { return nil }
        return try JSONSerialization.jsonObject(with: data) as? [String: Any]
    }

    private static func matches(_ scope: [String: Any]?, _ link: Link) -> Bool {
        scope?["url"] as? String == link.url && scope?["owner"] as? String == link.owner && scope?["client"] as? String == link.client
    }

    private static func serverRestricted(_ journal: [String: Any], _ link: Link) -> Bool {
        let state = (journal["retention"] as? [String: Any])?["state"] as? String
        return restrictedClient == link.client || state == "paused" || state == "revoked" || journal["retentionChallenge"] as? Bool == true
    }

    private static func privateAllowed(_ journal: [String: Any], _ link: Link) -> Bool {
        let profile = journal["profile"] as? [String: Any]
        let retention = journal["retention"] as? [String: Any]
        return matches(profile, link) && profile?["paused"] as? Bool != true && journal["retentionBlocked"] as? Bool != true &&
            !serverRestricted(journal, link) && (retention?["state"] as? String != "active" ||
                retention?["revision"] as? String == journal["retentionAck"] as? String)
    }

    private static func credential() throws -> Link? {
        var query = key
        query[kSecReturnData as String] = true
        var result: CFTypeRef?
        let code = SecItemCopyMatching(query as CFDictionary, &result)
        if code == errSecItemNotFound { return nil }
        guard code == errSecSuccess, let data = result as? Data else { throw ClockFailure(code: "storage") }
        return try JSONDecoder().decode(Link.self, from: data)
    }

    private static func store(_ link: Link) throws {
        let data = try JSONEncoder().encode(link)
        let update = [kSecValueData as String: data]
        let result = SecItemUpdate(key as CFDictionary, update as CFDictionary)
        if result == errSecSuccess { return }
        guard result == errSecItemNotFound else { throw ClockFailure(code: "storage") }
        var attributes = key.merging(update) { $1 }
        attributes[kSecAttrAccessible as String] = kSecAttrAccessibleAfterFirstUnlockThisDeviceOnly
        guard SecItemAdd(attributes as CFDictionary, nil) == errSecSuccess else { throw ClockFailure(code: "storage") }
    }

    static func unlink(_ input: [String: Any]) async throws {
        if let link = try credential() {
            guard matches(input["scope"] as? [String: Any], link) else { throw ClockFailure(code: "scope") }
            if input["localOnly"] as? Bool != true {
                // A paused link may still retire its own token.
                do {
                    let result = try await send(method: "POST", url: link.url + mobile + "/auth/revoke",
                                                token: link.token, body: [:], anchor: try link.ca.map(certificate))
                    guard result["status"] as? String == "revoked" else { throw ClockFailure(code: "invalid") }
                } catch let error as ClockFailure where error.status == 401 {}
                guard let current = try credential(), matches(current.publicProfile, link) else { throw ClockFailure(code: "scope") }
            }
        }
        let result = SecItemDelete(key as CFDictionary)
        guard result == errSecSuccess || result == errSecItemNotFound else { throw ClockFailure(code: "storage") }
        restrictedClient = nil
    }

    static func matchesPairingProfile(_ scope: [String: Any], url: String) -> Bool {
        guard let link = try? credential(), let journal = try? journal(), (try? baseURL(url)) == url else { return false }
        return url == link.url && matches(scope, link) && scope["paused"] as? Bool == false && privateAllowed(journal, link)
    }

    private static func baseURL(_ raw: String) throws -> String {
        guard var value = URLComponents(string: raw.trimmingCharacters(in: .whitespacesAndNewlines)),
              value.scheme?.lowercased() == "https", let host = value.host, !host.isEmpty,
              value.user == nil, value.password == nil, value.query == nil, value.fragment == nil
        else { throw ClockFailure(code: "transport") }
        value.scheme = "https"
        value.host = host.lowercased()
        if value.port == 443 { value.port = nil }
        if !value.percentEncodedPath.components(separatedBy: "/").allSatisfy({ part in
            part != "." && part != ".." && part.range(of: #"^[A-Za-z0-9_.-]*$"#, options: .regularExpression) != nil
        }) { throw ClockFailure(code: "transport") }
        guard let url = value.url else { throw ClockFailure(code: "transport") }
        return String(url.absoluteString.reversed().drop(while: { $0 == "/" }).reversed())
    }

    static func localProfile(_ raw: String) throws -> [String: String] {
        let prefix = "WEBCLOCK-SERVER:"
        guard raw.utf8.count <= 1280, raw.hasPrefix(prefix),
              let profile = (try? JSONSerialization.jsonObject(with: Data(raw.dropFirst(prefix.count).utf8))) as? [String: String],
              let url = profile["url"], url == (try? baseURL(url)) else { throw ClockFailure(code: "invalid") }
        if profile.count == 1 { return profile }
        guard profile.count == 2, let address = URLComponents(string: url), let host = address.host, localHost(host),
              address.path.isEmpty, (1...65535).contains(address.port ?? 443),
              let ca = profile["ca"] else { throw ClockFailure(code: "invalid") }
        _ = try certificate(ca)
        return profile
    }

    private static func localHost(_ host: String) -> Bool {
        if host.hasSuffix(".local") { return true }
        let labels = host.split(separator: ".", omittingEmptySubsequences: false)
        let address = labels.compactMap { UInt8($0) }
        guard labels.count == 4, address.count == 4 else { return false }
        return address[0] == 10 || (address[0] == 172 && (16...31).contains(address[1])) ||
            (address[0] == 192 && address[1] == 168)
    }

    private static func certificate(_ value: String) throws -> SecCertificate {
        guard value.utf8.count <= 640,
              value.range(of: #"\A[A-Za-z0-9+/]{128,640}={0,2}\z"#, options: .regularExpression) != nil,
              let bytes = Data(base64Encoded: value), bytes.base64EncodedString() == value,
              let result = SecCertificateCreateWithData(nil, bytes as CFData), SecCertificateCopyData(result) as Data == bytes else {
            throw ClockFailure(code: "invalid")
        }
        return result
    }

    static func deskPairingCA(_ scope: [String: Any], url: String) throws -> String? {
        guard matchesPairingProfile(scope, url: url) else { throw DeskPairingFailure.unavailable }
        return try credential()?.ca
    }

    static func connect(_ args: [String: Any]) async throws -> [String: Any] {
        let base = try baseURL(args["url"] as? String ?? "")
        let expected = args["expected"] as? [String: Any]
        let existing = try credential()
        if let expected, expected["url"] as? String != base { throw ClockFailure(code: "scope") }
        if let existing, let journal = try journal(), matches(expected, existing), serverRestricted(journal, existing) {
            throw ClockFailure(code: "sync_unavailable")
        }
        var ca = existing?.url == base ? existing?.ca : nil
        if let qr = args["localProfile"] as? String, !qr.isEmpty {
            let local = try localProfile(qr)
            guard local["url"] == base, existing == nil || local["ca"] == ca else { throw ClockFailure(code: "scope") }
            ca = local["ca"]
        }
        let anchor = try ca.map(certificate)
        let username = (args["username"] as? String ?? "").trimmingCharacters(in: .whitespacesAndNewlines)
        let password = args["password"] as? String ?? ""
        guard username.isEmpty == password.isEmpty, username.count <= 255, password.count <= 1024 else {
            throw ClockFailure(code: "invalid_login")
        }
        if username.isEmpty, let existing, existing.url == base {
            do {
                let profile = try await send(method: "GET", url: base + mobile + "/me", token: existing.token, anchor: anchor)
                guard (profile["client"] as? [String: Any])?["owner_id"] as? String == existing.owner,
                      expected == nil || expected?["owner"] as? String == existing.owner else {
                    throw ClockFailure(code: "scope")
                }
                return existing.publicProfile
            } catch let error as ClockFailure where error.status == 401 {}
        }
        let config = URLSessionConfiguration.ephemeral
        config.timeoutIntervalForRequest = 12
        config.timeoutIntervalForResource = 20
        let session = URLSession(configuration: config, delegate: NoRedirects(anchor: anchor), delegateQueue: nil)
        defer { session.finishTasksAndInvalidate() }
        let csrfResponse = try await send(method: "GET", url: base + "/api/csrf", session: session)
        guard var csrf = csrfResponse["csrf_token"] as? String else { throw ClockFailure(code: "invalid_login") }
        if !username.isEmpty {
            let signed = try await send(method: "POST", url: base + "/login", body: ["username": username, "password": password],
                                        csrf: csrf, session: session)
            guard let value = signed["csrf_token"] as? String else { throw ClockFailure(code: "invalid_login") }
            csrf = value
        }
        let response = try await send(method: "POST", url: base + mobile + "/auth/token",
                                      body: ["name": "WebClock iOS"], csrf: csrf, session: session)
        guard let client = response["client"] as? [String: Any], let id = client["id"] as? String,
              let owner = client["owner_id"] as? String, let token = client["token"] as? String else {
            throw ClockFailure(code: "invalid_login")
        }
        if let expected, expected["owner"] as? String != owner {
            _ = try? await send(method: "POST", url: base + mobile + "/auth/revoke", token: token, body: [:], anchor: anchor)
            throw ClockFailure(code: "scope")
        }
        let linked = Link(url: base, owner: owner, client: id, token: token, ca: ca)
        try store(linked)
        return linked.publicProfile
    }

    static func request(_ args: [String: Any]) async throws -> Any {
        guard let link = try credential() else { throw ClockFailure(code: "unauthorized") }
        guard matches(args["scope"] as? [String: Any], link) else { throw ClockFailure(code: "unauthorized") }
        guard let journal = try journal(), matches(journal["profile"] as? [String: Any], link) else { throw ClockFailure(code: "scope") }
        guard let route = args["route"] as? String, let method = args["method"] as? String else { throw ClockFailure(code: "invalid") }
        let retention = route == "/retention"
        if retention {
            guard ["GET", "POST"].contains(method) else { throw ClockFailure(code: "invalid") }
        } else {
            guard ["GET", "POST", "PATCH", "DELETE"].contains(method), route.range(of: routePattern, options: .regularExpression) != nil
            else { throw ClockFailure(code: "invalid") }
            guard privateAllowed(journal, link) else { throw ClockFailure(code: "sync_unavailable") }
        }
        do {
            let result = try await send(method: method, url: link.url + mobile + route, token: link.token,
                                        body: args["body"] as? [String: Any], match: args["match"] as? String,
                                        anchor: try link.ca.map(certificate))
            guard let current = try credential(), matches(current.publicProfile, link) else { throw ClockFailure(code: "scope") }
            if retention && method == "GET" {
                let active = result["state"] as? String == "active" && result["owner_id"] as? String == link.owner &&
                    result["client_id"] as? String == link.client
                restrictedClient = active ? nil : link.client
            }
            return result
        } catch let error as ClockFailure where error.status == 403 && ["sync_paused", "sync_revoked"].contains(error.code) {
            if let current = try credential(), matches(current.publicProfile, link) { restrictedClient = link.client }
            throw error
        }
    }

    private static func send(method: String, url: String, token: String? = nil, body: [String: Any]? = nil,
                             match: String? = nil, csrf: String? = nil, session: URLSession? = nil,
                             anchor: SecCertificate? = nil) async throws -> [String: Any] {
        guard let endpoint = URL(string: url) else { throw ClockFailure(code: "transport") }
        let config = URLSessionConfiguration.ephemeral
        config.timeoutIntervalForRequest = 12
        config.timeoutIntervalForResource = 20
        config.httpShouldSetCookies = false
        let active = session ?? URLSession(configuration: config, delegate: NoRedirects(anchor: anchor), delegateQueue: nil)
        defer { if session == nil { active.finishTasksAndInvalidate() } }
        var request = URLRequest(url: endpoint, cachePolicy: .reloadIgnoringLocalCacheData)
        request.httpMethod = method
        request.httpShouldHandleCookies = session != nil
        request.setValue("application/json", forHTTPHeaderField: "Accept")
        if let token { request.setValue("Bearer " + token, forHTTPHeaderField: "Authorization") }
        if let csrf { request.setValue(csrf, forHTTPHeaderField: "X-CSRF-Token") }
        if let match, match.range(of: #"^[A-Za-z0-9_-]{1,128}$"#, options: .regularExpression) != nil {
            request.setValue("\"" + match + "\"", forHTTPHeaderField: "If-Match")
        }
        if let body {
            request.setValue("application/json", forHTTPHeaderField: "Content-Type")
            request.httpBody = try JSONSerialization.data(withJSONObject: body)
        }
        let received: (Data, URLResponse)
        do { received = try await active.data(for: request) }
        catch { throw ClockFailure(code: "network") }
        let (data, http) = received
        guard let http = http as? HTTPURLResponse, data.count < 8_000_000 else { throw ClockFailure(code: "invalid") }
        let object = (try? JSONSerialization.jsonObject(with: data)) as? [String: Any]
        guard (200..<300).contains(http.statusCode) else {
            let code = http.statusCode == 401 ? "unauthorized" : object?["code"] as? String ?? "server"
            throw ClockFailure(code: code, status: http.statusCode)
        }
        guard let object else { throw ClockFailure(code: "invalid") }
        return object
    }
}
