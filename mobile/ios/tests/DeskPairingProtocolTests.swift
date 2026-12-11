import CryptoKit
import Foundation

@main
enum DeskPairingProtocolTests {
    static func main() throws {
        let password = "ABCDEFGHJKMN"
        let qr = "WIFI:T:WPA;S:WebClock-Pair;P:\(password);;"
        precondition(DeskPairingPacket.password(in: qr) == password)
        precondition(DeskPairingPacket.password(in: qr + "\n") == nil)
        precondition(DeskPairingPacket.password(in: qr.replacingOccurrences(of: "WebClock-Pair", with: "WebClock-Setup")) == nil)
        precondition(DeskPairingPacket.password(in: qr.replacingOccurrences(of: "JKMN", with: "JKMO")) == nil)

        let now = Date(timeIntervalSince1970: 1_800_000_000)
        let expiry = 1_800_000_600_000
        let value = #"{"url":"https://clock.example:8443/server","group":"0123456789abcdef0123456789abcdef","code":"ABCD23"}"#
        let invite = try DeskPairingInvite(value: value, expires: expiry, now: now)
        precondition(invite.payload == Data(value.utf8))
        let localValue = value.replacingOccurrences(of: "clock.example:8443/server", with: "clock.local:8443")
        let ca = String(repeating: "AA+/", count: 110)
        let localInvite = try DeskPairingInvite(value: localValue, expires: expiry, now: now, ca: ca)
        precondition(localInvite.payload == Data((localValue.dropLast() + ",\"ca\":\"\(ca)\"}").utf8))
        let ungroupedValue = localValue.replacingOccurrences(of: "0123456789abcdef0123456789abcdef", with: "")
        let ungrouped = try DeskPairingInvite(value: ungroupedValue, expires: expiry, now: now, ca: ca)
        precondition(ungrouped.payload == Data((ungroupedValue.dropLast() + ",\"ca\":\"\(ca)\"}").utf8))
        rejects(.unavailable) { try DeskPairingInvite(
            value: ungroupedValue.replacingOccurrences(of: #""group":"""#, with: #""group":"invalid""#),
            expires: expiry, now: now) }
        rejects(.expired) { try DeskPairingInvite(value: value, expires: expiry + 1, now: now) }
        rejects(.expired) { try DeskPairingInvite(value: value, expires: 1_800_000_000_000, now: now) }
        rejects(.expired) { try DeskPairingInvite(value: value, expires: true, now: now) }
        rejects(.expired) { try DeskPairingInvite(value: value, expires: String(expiry), now: now) }
        rejects(.unavailable) { try DeskPairingInvite(value: value + String(repeating: " ", count: 600), expires: expiry, now: now) }
        rejects(.unavailable) { try DeskPairingInvite(value: value.replacingOccurrences(of: "https://", with: "http://"), expires: expiry, now: now) }
        rejects(.unavailable) { try DeskPairingInvite(value: value.replacingOccurrences(of: "clock.example", with: "user@clock.example"), expires: expiry, now: now) }
        rejects(.unavailable) { try DeskPairingInvite(value: value.replacingOccurrences(of: "ABCD23", with: "ABCL23"), expires: expiry, now: now) }

        // SHA-256 fixture for the ASCII protocol label, newline, and synthetic password above.
        let key = SymmetricKey(data: Data([0x22, 0xcc, 0x07, 0x76, 0x18, 0x4d, 0x6c, 0xb2,
                                          0x11, 0xb2, 0xa8, 0xf5, 0x31, 0xe7, 0xd8, 0xbc,
                                          0x31, 0x66, 0x7e, 0xe4, 0x03, 0x11, 0x3e, 0x67,
                                          0xe7, 0xe2, 0x7c, 0xec, 0x8f, 0x83, 0x90, 0x17]))
        let packet = try DeskPairingPacket(payload: invite.payload, password: password)
        let anotherPacket = try DeskPairingPacket(payload: invite.payload, password: password)
        let box = try AES.GCM.SealedBox(combined: packet.body)
        let opened = try AES.GCM.open(box, using: key)
        precondition(opened == invite.payload && packet.body.count == invite.payload.count + 28)
        precondition(packet.body.prefix(12) != anotherPacket.body.prefix(12))
        let wire = packet.request(host: "172.31.255.1")
        let separator = wire.range(of: Data("\r\n\r\n".utf8))!
        let header = String(decoding: wire[..<separator.lowerBound], as: UTF8.self)
        precondition(header.hasPrefix("POST /webclock-pair/native HTTP/1.1\r\nHost: 172.31.255.1\r\n"))
        precondition(header.contains("\r\nContent-Type: application/octet-stream\r\nContent-Length: \(packet.body.count)"))
        precondition(wire[separator.upperBound...] == packet.body)

        let receipt = Data("WebClock QR pairing ACK v1\n".utf8) + packet.body.prefix(12)
        let ack = HMAC<SHA256>.authenticationCode(for: receipt, using: key).map { String(format: "%02x", $0) }.joined()
        let responseHeader = "HTTP/1.1 200 OK\r\nContent-Length: 64\r\n\r\n"
        let response = Data((responseHeader + ack).utf8)
        let partial = try packet.verifiedResponse(response.dropLast(), complete: false)
        let valid = try packet.verifiedResponse(response, complete: false)
        let closeDelimited = try packet.verifiedResponse(Data(("HTTP/1.0 200 OK\r\n\r\n" + ack).utf8), complete: true)
        precondition(!partial && valid && closeDelimited)
        rejects(.portal) { try anotherPacket.verifiedResponse(response, complete: true) }
        rejects(.portal) { try packet.verifiedResponse(response.dropLast(), complete: true) }
        rejects(.portal) { try packet.verifiedResponse(response + Data([10]), complete: true) }
        rejects(.portal) { try packet.verifiedResponse(Data((responseHeader + ack.uppercased()).utf8), complete: true) }
        rejects(.portal) { try packet.verifiedResponse(Data(("HTTP/1.1 302 Found\r\n\r\n" + ack).utf8), complete: true) }
        rejects(.portal) { try packet.verifiedResponse(Data(("HTTP/1.1 200 OK\r\nTransfer-Encoding: chunked\r\n\r\n" + ack).utf8), complete: true) }
        print("DeskPairingProtocolTests passed")
    }

    private static func rejects<T>(_ expected: DeskPairingFailure, _ operation: () throws -> T) {
        do {
            _ = try operation()
            preconditionFailure("Expected \(expected.rawValue)")
        } catch {
            precondition(error as? DeskPairingFailure == expected)
        }
    }
}
