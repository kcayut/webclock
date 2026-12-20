import CoreFoundation
import CryptoKit
import Foundation

enum DeskPairingFailure: String, Error {
    case cancelled = "desk_scan_cancelled"
    case unavailable = "desk_scan_unavailable"
    case bluetooth = "desk_ble_unavailable"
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

struct DeskBluetoothSettings {
    let ssid, psk: Data
    let alarm: UInt16
    let enrollAlarm: Bool

    init(_ input: [String: Any], pairing: Bool) throws {
        let mode = pairing ? "pair" : input["mode"] as? String
        enrollAlarm = mode == "alarmAccess"
        if mode == "wifi" || (pairing && (input["ssid"] != nil || input["psk"] != nil)) {
            guard let name = input["ssid"] as? String, let password = input["psk"] as? String,
                  (1...32).contains(name.utf8.count), !name.utf8.contains(where: { [0, 10, 13].contains($0) }),
                  password.isEmpty || password.range(of: #"\A(?:[ -~]{8,63}|[0-9a-fA-F]{64})\z"#,
                                                        options: .regularExpression) != nil else {
                throw DeskPairingFailure.bluetooth
            }
            ssid = Data(name.utf8)
            psk = Data(password.utf8)
        } else {
            guard pairing || enrollAlarm || mode == "clock" || mode == "alarm" else { throw DeskPairingFailure.bluetooth }
            ssid = Data()
            psk = Data()
        }
        if mode == "alarm" {
            guard let value = input["alarm"] as? NSNumber, CFGetTypeID(value) != CFBooleanGetTypeID(),
                  let minutes = UInt16(exactly: value.doubleValue), minutes < 2880 else {
                throw DeskPairingFailure.bluetooth
            }
            alarm = minutes
        } else {
            alarm = .max
        }
    }

    func payload(invite: Data, now: Date = Date()) throws -> Data {
        let timestamp = alarm == .max ? now.timeIntervalSince1970.rounded(.down) : 0
        guard invite.count <= 1280, (alarm == .max || invite.isEmpty),
              let seconds = UInt32(exactly: timestamp), alarm != .max || (1704067200..<4102444800).contains(seconds)
        else { throw DeskPairingFailure.bluetooth }
        var data = Data([1, UInt8(ssid.count), UInt8(psk.count)])
        withUnsafeBytes(of: alarm.bigEndian) { data.append(contentsOf: $0) }
        withUnsafeBytes(of: seconds.bigEndian) { data.append(contentsOf: $0) }
        return data + ssid + psk + invite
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

    static func bleName(in qr: String) -> String? {
        guard qr.range(of: #"\AWEBCLOCK-BLE:1:WC[A-HJ-NP-Z2-9]{6}:[A-HJ-NP-Z2-9]{32}\z"#,
                       options: .regularExpression) != nil else { return nil }
        return String(qr.split(separator: ":")[2])
    }

    var frame: Data { Data([UInt8(body.count >> 8), UInt8(body.count & 255)]) + body }

    func acceptsBle(_ value: Data) -> Bool {
        let digest = HMAC<SHA256>.authenticationCode(for: receipt, using: key)
        guard value.count == 16 else { return false }
        return zip(value, digest).reduce(UInt8.zero) { $0 | ($1.0 ^ $1.1) } == 0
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

enum DeskAlarmProtocol {
    static let chunk = 20
    static let maxReply = 6144 + 28

    static func name(for key: Data) -> String {
        "WA" + SHA256.hash(data: key).prefix(3).map { String(format: "%02X", $0) }.joined()
    }

    static func provision(_ key: Data) -> Data {
        Data([1, 0, 0, 255, 254, 0, 0, 0, 0]) + key
    }

    static func frame(key: Data, challenge: Data, nonce: AES.GCM.Nonce, request: Data) throws -> Data {
        guard key.count == 32, challenge.count == 16, (1...512).contains(request.count) else {
            throw DeskPairingFailure.bluetooth
        }
        let sealed = try AES.GCM.seal(request, using: SymmetricKey(data: key), nonce: nonce,
                                      authenticating: Data("WC-A1-Q".utf8) + challenge)
        guard let body = sealed.combined else { throw DeskPairingFailure.bluetooth }
        return Data([UInt8(body.count >> 8), UInt8(body.count & 255)]) + body
    }

    static func open(key: Data, challenge: Data, requestNonce: Data, response: Data) throws -> Data {
        guard (29...maxReply).contains(response.count) else { throw DeskPairingFailure.bluetooth }
        return try AES.GCM.open(AES.GCM.SealedBox(combined: response), using: SymmetricKey(data: key),
                                authenticating: Data("WC-A1-R".utf8) + challenge + requestNonce)
    }
}
