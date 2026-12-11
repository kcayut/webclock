import CoreFoundation
import CryptoKit
import Foundation

enum DeskPairingFailure: String, Error {
    case cancelled = "desk_scan_cancelled"
    case unavailable = "desk_scan_unavailable"
    case hotspot = "desk_hotspot_failed"
    case portal = "desk_portal_failed"
    case expired = "desk_invite_expired"
}

struct DeskPairingInvite {
    let payload: Data
    let url: String
    let expires: Date

    init(value: Any?, expires: Any?, now: Date = Date(), ca: String? = nil) throws {
        guard let number = expires as? NSNumber, CFGetTypeID(number) != CFBooleanGetTypeID(),
              number.doubleValue.isFinite, number.doubleValue.rounded(.towardZero) == number.doubleValue else {
            throw DeskPairingFailure.expired
        }
        let deadline = Date(timeIntervalSince1970: number.doubleValue / 1000)
        let remaining = deadline.timeIntervalSince(now)
        guard remaining > 0, remaining <= 600 else {
            throw DeskPairingFailure.expired
        }
        guard let value = value as? String, (1...600).contains(value.utf8.count),
              let fields = (try? JSONSerialization.jsonObject(with: Data(value.utf8))) as? [String: String],
              fields.count == 3, let url = fields["url"], let group = fields["group"], let code = fields["code"],
              url.utf8.count <= 320,
              url.range(of: #"\Ahttps://[A-Za-z0-9.\[\]:-]{1,96}(/[A-Za-z0-9_.-]*)*\z"#,
                        options: .regularExpression) != nil,
              let target = URLComponents(string: url), let host = target.host, !host.isEmpty, !url.hasSuffix("/"),
              group.isEmpty || group.range(of: #"\A[0-9a-f]{32}\z"#, options: .regularExpression) != nil,
              code.range(of: #"\A[A-HJKM-NP-Z2-9]{6}\z"#, options: .regularExpression) != nil else {
            throw DeskPairingFailure.unavailable
        }
        // The desk portal requires compact JSON and these fields are restricted to unescaped ASCII.
        let root = ca.map { ",\"ca\":\"\($0)\"" } ?? ""
        self.payload = Data("{\"url\":\"\(url)\",\"group\":\"\(group)\",\"code\":\"\(code)\"\(root)}".utf8)
        self.url = url
        self.expires = deadline
    }
}

struct DeskPairingPacket {
    static let ssid = "WebClock-Pair"
    private static let qrPrefix = "WIFI:T:WPA;S:\(ssid);P:"
    static let responseLimit = 4096

    static func password(in qr: String) -> String? {
        guard qr.utf8.count == qrPrefix.utf8.count + 14, qr.hasPrefix(qrPrefix), qr.hasSuffix(";;") else { return nil }
        let password = qr.dropFirst(qrPrefix.count).dropLast(2)
        guard password.range(of: #"\A[A-HJ-NP-Z2-9]{12}\z"#, options: .regularExpression) != nil else { return nil }
        return String(password)
    }

    let body: Data
    private let key: SymmetricKey
    private let receipt: Data

    init(payload: Data, password: String) throws {
        let key = SymmetricKey(data: SHA256.hash(data: Data("WebClock QR pairing v1\n\(password)".utf8)))
        let nonce = AES.GCM.Nonce()
        guard let body = try AES.GCM.seal(payload, using: key, nonce: nonce).combined else {
            throw DeskPairingFailure.portal
        }
        self.body = body
        self.key = key
        receipt = Data("WebClock QR pairing ACK v1\n".utf8) + body.prefix(12)
    }

    func request(host: String) -> Data {
        Data(("POST /webclock-pair/native HTTP/1.1\r\nHost: \(host)\r\nConnection: close\r\n" +
              "Content-Type: application/octet-stream\r\nContent-Length: \(body.count)\r\n\r\n").utf8) + body
    }

    func verifiedResponse(_ response: Data, complete: Bool) throws -> Bool {
        guard response.count <= Self.responseLimit else { throw DeskPairingFailure.portal }
        guard let boundary = response.range(of: Data("\r\n\r\n".utf8)) else {
            if complete { throw DeskPairingFailure.portal }
            return false
        }
        guard let header = String(data: response[..<boundary.lowerBound], encoding: .ascii) else {
            throw DeskPairingFailure.portal
        }
        let lines = header.components(separatedBy: "\r\n")
        let status = lines[0].split(separator: " ", maxSplits: 2, omittingEmptySubsequences: false)
        guard status.count >= 2, status[0] == "HTTP/1.1" || status[0] == "HTTP/1.0", status[1] == "200" else {
            throw DeskPairingFailure.portal
        }
        var hasLength = false
        for line in lines.dropFirst() {
            let field = line.split(separator: ":", maxSplits: 1, omittingEmptySubsequences: false)
            guard field.count == 2, field[0].range(of: #"\A[!#$%&'*+.^_`|~0-9A-Za-z-]+\z"#,
                                                    options: .regularExpression) != nil else {
                throw DeskPairingFailure.portal
            }
            switch field[0].lowercased() {
            // shortcut: the desk portal sends an unchunked response, add decoding if the portal changes its framing.
            case "transfer-encoding": throw DeskPairingFailure.portal
            case "content-length":
                guard !hasLength, field[1].trimmingCharacters(in: .whitespaces) == "64" else {
                    throw DeskPairingFailure.portal
                }
                hasLength = true
            default: break
            }
        }
        let ack = response[boundary.upperBound...]
        guard ack.count <= 64 else { throw DeskPairingFailure.portal }
        if !complete && (!hasLength || ack.count < 64) { return false }
        guard ack.count == 64 else { throw DeskPairingFailure.portal }
        var digest = Data(capacity: 32)
        var byte: UInt8 = 0
        for (index, hex) in ack.enumerated() {
            let nibble: UInt8
            switch hex {
            case 48...57: nibble = hex - 48
            case 97...102: nibble = hex - 87
            default: throw DeskPairingFailure.portal
            }
            byte = (byte << 4) | nibble
            if index % 2 == 1 { digest.append(byte) }
        }
        guard HMAC<SHA256>.isValidAuthenticationCode(digest, authenticating: receipt, using: key) else {
            throw DeskPairingFailure.portal
        }
        return true
    }
}
