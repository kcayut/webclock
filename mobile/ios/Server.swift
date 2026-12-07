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
    var publicProfile: [String: Any] { ["url": url, "owner": owner, "client": client, "paused": false] }
}

final class NoRedirects: NSObject, URLSessionTaskDelegate {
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
    private static let routePattern = #"^(?:/targets|/groups/[A-Za-z0-9_-]{1,128}/invite|/devices/[A-Za-z0-9_-]{1,128}/reminders|/(alarms|devices|groups)(/[A-Za-z0-9_-]{1,128})?(/(alarm-sync|authorization|sync|deliveries))?(\?device_id=[A-Za-z0-9_-]{1,128}(&device_id=[A-Za-z0-9_-]{1,128}){0,9})?)$"#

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

    static func unlink() throws {
        let result = SecItemDelete(key as CFDictionary)
        guard result == errSecSuccess || result == errSecItemNotFound else { throw ClockFailure(code: "storage") }
    }

    static func matchesPairingProfile(_ scope: [String: Any], url: String) -> Bool {
        guard let link = try? credential(), (try? baseURL(url)) == url else { return false }
        return url == link.url && scope["url"] as? String == link.url && scope["owner"] as? String == link.owner &&
            scope["client"] as? String == link.client && scope["paused"] as? Bool == false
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

    static func connect(_ args: [String: Any]) async throws -> [String: Any] {
        let base = try baseURL(args["url"] as? String ?? "")
        let expected = args["expected"] as? [String: Any]
        let existing = try credential()
        if let expected, expected["url"] as? String != base { throw ClockFailure(code: "scope") }
        let username = (args["username"] as? String ?? "").trimmingCharacters(in: .whitespacesAndNewlines)
        let password = args["password"] as? String ?? ""
        guard username.isEmpty == password.isEmpty, username.count <= 255, password.count <= 1024 else {
            throw ClockFailure(code: "invalid_login")
        }
        if username.isEmpty, let existing, existing.url == base {
            do {
                let profile = try await send(method: "GET", url: base + mobile + "/me", token: existing.token)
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
        let session = URLSession(configuration: config, delegate: NoRedirects(), delegateQueue: nil)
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
            _ = try? await send(method: "POST", url: base + mobile + "/auth/revoke", token: token, body: [:])
            throw ClockFailure(code: "scope")
        }
        let linked = Link(url: base, owner: owner, client: id, token: token)
        try store(linked)
        return linked.publicProfile
    }

    static func request(_ args: [String: Any]) async throws -> Any {
        guard let link = try credential() else { throw ClockFailure(code: "unauthorized") }
        guard let scope = args["scope"] as? [String: Any], scope["url"] as? String == link.url,
              scope["owner"] as? String == link.owner, scope["client"] as? String == link.client
        else { throw ClockFailure(code: "unauthorized") }
        guard let route = args["route"] as? String, route.range(of: routePattern, options: .regularExpression) != nil,
              let method = args["method"] as? String, ["GET", "POST", "PATCH", "DELETE"].contains(method)
        else { throw ClockFailure(code: "invalid") }
        return try await send(method: method, url: link.url + mobile + route, token: link.token,
                              body: args["body"] as? [String: Any], match: args["match"] as? String)
    }

    private static func send(method: String, url: String, token: String? = nil, body: [String: Any]? = nil,
                             match: String? = nil, csrf: String? = nil, session: URLSession? = nil) async throws -> [String: Any] {
        guard let endpoint = URL(string: url) else { throw ClockFailure(code: "transport") }
        let config = URLSessionConfiguration.ephemeral
        config.timeoutIntervalForRequest = 12
        config.timeoutIntervalForResource = 20
        config.httpShouldSetCookies = false
        let active = session ?? URLSession(configuration: config, delegate: NoRedirects(), delegateQueue: nil)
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
