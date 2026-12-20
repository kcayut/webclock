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
        let bleQR = "WEBCLOCK-BLE:1:WCAB2345:AAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAA"
        precondition(DeskPairingPacket.bleName(in: bleQR) == "WCAB2345")
        precondition(DeskPairingPacket.bleName(in: bleQR + "\n") == nil)
        precondition(DeskPairingPacket.bleName(in: bleQR.replacingOccurrences(of: "A", with: "I")) == nil)
        let settings = try DeskBluetoothSettings(["ssid": "Cafe", "psk": "abcdefgh"], pairing: true)
        let nearby = Data(#"{"url":"https://clock.example","group":"","code":"AB2345"}"#.utf8)
        let bytes = try settings.payload(invite: nearby, now: now)
        precondition(bytes == Data([1,4,8,255,255,0x6b,0x49,0xd2,0]) + Data("Cafeabcdefgh".utf8) + nearby)
        let ble = try DeskPairingPacket(payload: bytes, password: bleQR)
        let bleKey = SymmetricKey(data: SHA256.hash(data: Data("WebClock QR pairing v1\n\(bleQR)".utf8)))
        let bleOpened = try AES.GCM.open(AES.GCM.SealedBox(combined: ble.frame.dropFirst(2)), using: bleKey)
        precondition(bleOpened == bytes && ble.frame.prefix(2) == Data([0,107]))
        let signed = Data("WebClock QR pairing ACK v1\n".utf8) + ble.body.prefix(12)
        var receiptBytes = Data(HMAC<SHA256>.authenticationCode(for: signed, using: bleKey).prefix(16))
        precondition(ble.acceptsBle(receiptBytes))
        receiptBytes[0] ^= 1
        precondition(!ble.acceptsBle(receiptBytes) && !ble.acceptsBle(receiptBytes.dropLast()))
        let alarm = try DeskBluetoothSettings(["mode": "alarm", "alarm": 1890], pairing: false)
        let alarmBytes = try alarm.payload(invite: Data(), now: now)
        precondition(alarmBytes == Data([1,0,0,7,0x62,0,0,0,0]))
        rejects(.bluetooth) { try alarm.payload(invite: nearby, now: now) }
        rejects(.bluetooth) { try DeskBluetoothSettings(["mode": "alarm", "alarm": true], pairing: false) }
        rejects(.bluetooth) { try DeskBluetoothSettings(["ssid": String(repeating: "家", count: 11), "psk": ""], pairing: true) }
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
        try persistentAlarmFrames()
        print("DeskPairingProtocolTests passed")
    }

    private static func persistentAlarmFrames() throws {
        let key = Data((0..<32).map(UInt8.init))
        let challenge = Data((32..<48).map(UInt8.init))
        let nonce = try AES.GCM.Nonce(data: Data((48..<60).map(UInt8.init)))
        let settings = try DeskBluetoothSettings(["mode": "alarmAccess"], pairing: false)
        precondition(settings.enrollAlarm)
        precondition(DeskAlarmProtocol.name(for: key) == "WA630DCD")
        precondition(DeskAlarmProtocol.provision(key) == Data([1, 0, 0, 255, 254, 0, 0, 0, 0]) + key)
        let frame = try DeskAlarmProtocol.frame(key: key, challenge: challenge, nonce: nonce,
                                               request: Data(#"{"op":"list"}"#.utf8))
        precondition(frame.map { String(format: "%02x", $0) }.joined() ==
            "0029303132333435363738393a3bc8175eb0cb55686f4340face6f9b261ef07e88abbe5db95a0171e2741d")
        let hex = Array("3c3d3e3f40414243444546470cfc4a84953ba0c48e984d434568016e8edbe2a936568b081f844b4175b337")
        let envelope = Data(stride(from: 0, to: hex.count, by: 2).map { UInt8(String(hex[$0..<$0 + 2]), radix: 16)! })
        let opened = try DeskAlarmProtocol.open(key: key, challenge: challenge, requestNonce: Data(nonce),
                                                response: (Data([0, UInt8(envelope.count)]) + envelope).dropFirst(2))
        precondition(opened == Data(#"{"status":"ok"}"#.utf8))
        do {
            _ = try DeskAlarmProtocol.open(key: key, challenge: challenge, requestNonce: Data(repeating: 0, count: 12),
                                           response: envelope)
            preconditionFailure("Expected authentication failure")
        } catch let error as CryptoKitError {
            precondition(error == .authenticationFailure)
        }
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
