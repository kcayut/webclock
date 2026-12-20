import CoreBluetooth
import CryptoKit
import Security
import UIKit

@MainActor
enum DeskAlarmKeys {
    struct Entry: Codable {
        let name: String
        let key: Data
        var pending: Bool

        var publicValue: [String: Any] { ["name": name, "pending": pending] }
    }

    private static let item: [String: Any] = [
        kSecClass as String: kSecClassGenericPassword,
        kSecAttrService as String: "org.webclock.mobile.desk-alarms",
        kSecAttrAccount as String: "credentials"
    ]

    static func list() throws -> [Entry] {
        var query = item
        query[kSecReturnData as String] = true
        var result: CFTypeRef?
        let code = SecItemCopyMatching(query as CFDictionary, &result)
        if code == errSecItemNotFound { return [] }
        guard code == errSecSuccess, let data = result as? Data else { throw ClockFailure(code: "storage") }
        return try JSONDecoder().decode([Entry].self, from: data)
    }

    private static func save(_ entries: [Entry]) throws {
        let data = try JSONEncoder().encode(entries)
        let update = [kSecValueData as String: data]
        let result = SecItemUpdate(item as CFDictionary, update as CFDictionary)
        if result == errSecSuccess { return }
        guard result == errSecItemNotFound else { throw ClockFailure(code: "storage") }
        var attributes = item.merging(update) { $1 }
        attributes[kSecAttrAccessible as String] = kSecAttrAccessibleWhenUnlockedThisDeviceOnly
        guard SecItemAdd(attributes as CFDictionary, nil) == errSecSuccess else { throw ClockFailure(code: "storage") }
    }

    static func stage() throws -> Entry {
        var entries = try list()
        var key: Data
        var name: String
        repeat {
            key = SymmetricKey(size: .bits256).withUnsafeBytes { Data($0) }
            name = DeskAlarmProtocol.name(for: key)
        } while entries.contains(where: { $0.name == name })
        let entry = Entry(name: name, key: key, pending: true)
        entries.append(entry)
        try save(entries)
        return entry
    }

    static func confirm(_ name: String) throws {
        var entries = try list()
        guard let index = entries.firstIndex(where: { $0.name == name }) else { throw ClockFailure(code: "storage") }
        entries[index].pending = false
        try save(entries)
    }

    static func remove(_ name: String) throws {
        let entries = try list()
        let filtered = entries.filter { $0.name != name }
        if filtered.count != entries.count { try save(filtered) }
    }
}

@MainActor
final class DeskAlarmBluetooth: NSObject {
    private static let idleSeconds = 15
    private static let serviceID = CBUUID(string: "e621e329-2952-4cf8-9695-c47562aaee01")
    private static let alarmID = CBUUID(string: "e621e329-2952-4cf8-9695-c47562aaee03")
    private let entry: DeskAlarmKeys.Entry
    private let request: Data
    private let requestNonce = AES.GCM.Nonce()
    private var radio: CBCentralManager?
    private var desk: CBPeripheral?
    private var characteristic: CBCharacteristic?
    private var reply: CheckedContinuation<[String: Any], Error>?
    private var timeout: Task<Void, Never>?
    private var poll: Task<Void, Never>?
    private var challenge: Data?
    private var frame = Data()
    private var response = Data()
    private var offset = 0
    private var responseLength: Int?
    private var writingOffset = false

    init(entry: DeskAlarmKeys.Entry, request: Data) {
        self.entry = entry
        self.request = request
    }

    func run() async throws -> [String: Any] {
        guard UIApplication.shared.applicationState == .active else { throw DeskPairingFailure.cancelled }
        return try await withCheckedThrowingContinuation { continuation in
            reply = continuation
            armTimeout(seconds: 25)
            radio = CBCentralManager(delegate: self, queue: .main)
        }
    }

    func cancel() { finish(.failure(DeskPairingFailure.cancelled)) }

    private func armTimeout(seconds: Int) {
        timeout?.cancel()
        timeout = Task { [weak self] in
            try? await Task.sleep(for: .seconds(seconds))
            if !Task.isCancelled { self?.failed() }
        }
    }

    private func failed() { finish(.failure(ClockFailure(code: "desk_alarm_unreachable"))) }

    private func finish(_ result: Result<[String: Any], Error>) {
        guard let reply else { return }
        self.reply = nil
        timeout?.cancel()
        poll?.cancel()
        radio?.delegate = nil
        desk?.delegate = nil
        if radio?.isScanning == true { radio?.stopScan() }
        if let desk { radio?.cancelPeripheralConnection(desk) }
        radio = nil
        desk = nil
        characteristic = nil
        reply.resume(with: result)
    }

    private func next(_ peripheral: CBPeripheral, _ value: CBCharacteristic) {
        if offset < frame.count {
            let end = min(offset + DeskAlarmProtocol.chunk, frame.count)
            peripheral.writeValue(frame.subdata(in: offset..<end), for: value, type: .withResponse)
            offset = end
        } else {
            writingOffset = true
            let received = response.count
            peripheral.writeValue(Data([0, UInt8(received >> 8), UInt8(received & 255)]), for: value,
                                  type: .withResponse)
        }
    }
}

extension DeskAlarmBluetooth: @preconcurrency CBCentralManagerDelegate, @preconcurrency CBPeripheralDelegate {
    func centralManagerDidUpdateState(_ central: CBCentralManager) {
        guard central === radio else { return }
        switch central.state {
        case .unknown, .resetting: break
        case .poweredOn: central.scanForPeripherals(withServices: [Self.serviceID])
        default: finish(.failure(ClockFailure(code: "desk_alarm_bluetooth")))
        }
    }

    func centralManager(_ central: CBCentralManager, didDiscover peripheral: CBPeripheral,
                        advertisementData: [String: Any], rssi RSSI: NSNumber) {
        guard central === radio, desk == nil,
              advertisementData[CBAdvertisementDataLocalNameKey] as? String == entry.name else { return }
        central.stopScan()
        desk = peripheral
        peripheral.delegate = self
        armTimeout(seconds: Self.idleSeconds)
        central.connect(peripheral)
    }

    func centralManager(_ central: CBCentralManager, didConnect peripheral: CBPeripheral) {
        guard peripheral === desk else { return }
        armTimeout(seconds: Self.idleSeconds)
        peripheral.discoverServices([Self.serviceID])
    }

    func centralManager(_ central: CBCentralManager, didFailToConnect peripheral: CBPeripheral, error: Error?) {
        if peripheral === desk { failed() }
    }

    func centralManager(_ central: CBCentralManager, didDisconnectPeripheral peripheral: CBPeripheral, error: Error?) {
        if peripheral === desk { failed() }
    }

    func peripheral(_ peripheral: CBPeripheral, didDiscoverServices error: Error?) {
        guard peripheral === desk else { return }
        guard error == nil, let service = peripheral.services?.first(where: { $0.uuid == Self.serviceID }) else {
            failed()
            return
        }
        armTimeout(seconds: Self.idleSeconds)
        peripheral.discoverCharacteristics([Self.alarmID], for: service)
    }

    func peripheral(_ peripheral: CBPeripheral, didDiscoverCharacteristicsFor service: CBService, error: Error?) {
        guard peripheral === desk, characteristic == nil else { return }
        guard error == nil, service.uuid == Self.serviceID,
              let value = service.characteristics?.first(where: { $0.uuid == Self.alarmID }),
              value.properties.contains([.read, .write]) else { failed(); return }
        characteristic = value
        armTimeout(seconds: Self.idleSeconds)
        peripheral.readValue(for: value)
    }

    func peripheral(_ peripheral: CBPeripheral, didWriteValueFor value: CBCharacteristic, error: Error?) {
        guard peripheral === desk, value === characteristic else { return }
        guard error == nil else { failed(); return }
        armTimeout(seconds: Self.idleSeconds)
        if writingOffset { peripheral.readValue(for: value) }
        else { next(peripheral, value) }
    }

    func peripheral(_ peripheral: CBPeripheral, didUpdateValueFor value: CBCharacteristic, error: Error?) {
        guard peripheral === desk, value === characteristic else { return }
        guard error == nil, let packet = value.value else { failed(); return }
        do {
            guard let challenge else {
                frame = try DeskAlarmProtocol.frame(key: entry.key, challenge: packet, nonce: requestNonce, request: request)
                self.challenge = packet
                armTimeout(seconds: Self.idleSeconds)
                next(peripheral, value)
                return
            }
            if responseLength == nil, packet == Data([0]) {
                poll = Task { [weak self, weak peripheral, weak value] in
                    try? await Task.sleep(for: .milliseconds(80))
                    guard !Task.isCancelled, let self, let peripheral, let value,
                          peripheral === self.desk, value === self.characteristic else { return }
                    peripheral.readValue(for: value)
                }
                return
            }
            guard (1...DeskAlarmProtocol.chunk).contains(packet.count) else { failed(); return }
            if responseLength == nil {
                guard packet.count >= 2 else { failed(); return }
                let length = Int(packet[packet.startIndex]) << 8 | Int(packet[packet.startIndex + 1])
                guard (29...DeskAlarmProtocol.maxReply).contains(length) else { failed(); return }
                responseLength = length + 2
            }
            guard let responseLength, response.count + packet.count <= responseLength else { failed(); return }
            response.append(packet)
            armTimeout(seconds: Self.idleSeconds)
            if response.count == responseLength {
                let data = try DeskAlarmProtocol.open(key: entry.key, challenge: challenge,
                    requestNonce: Data(requestNonce), response: response.dropFirst(2))
                guard let result = try JSONSerialization.jsonObject(with: data) as? [String: Any] else { failed(); return }
                finish(.success(result))
            } else { next(peripheral, value) }
        } catch { failed() }
    }
}
