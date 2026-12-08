import AVFoundation
import Network
import NetworkExtension
import SwiftUI
import VisionKit

@MainActor
final class DeskPairing: NSObject, DataScannerViewControllerDelegate {
    private static weak var active: DeskPairing?
    private static var applyingHotspot = false

    private let invite: DeskPairingInvite?
    private let scopeIsCurrent: () -> Bool
    private var reply: CheckedContinuation<String, Error>?
    private var timer: Task<Void, Never>?
    private var worker: Task<Void, Never>?
    private var scanner: DataScannerViewController?
    private var modal: UINavigationController?
    private var hotspotConfigured = false
    private var packet: DeskPairingPacket?
    private var connections: [NWConnection] = []
    private var selected: NWConnection?
    private var response = Data()

    init(invite: DeskPairingInvite? = nil, scopeIsCurrent: @escaping () -> Bool = { true }) {
        self.invite = invite
        self.scopeIsCurrent = scopeIsCurrent
    }

    func run(from presenter: UIViewController) async throws -> String {
        guard invite.map({ $0.expires > Date() }) ?? true else { throw DeskPairingFailure.expired }
        guard Self.active == nil, !Self.applyingHotspot, DataScannerViewController.isSupported,
              presenter.viewIfLoaded?.window != nil, presenter.presentedViewController == nil,
              UIApplication.shared.applicationState == .active else { throw DeskPairingFailure.unavailable }
        Self.active = self
        return try await withCheckedThrowingContinuation { continuation in
            reply = continuation
            setTimeout(invite == nil ? 120 : .infinity, failure: .unavailable)
            worker = Task { [weak self, weak presenter] in
                let allowed = await AVCaptureDevice.requestAccess(for: .video)
                guard let self, self.reply != nil else { return }
                guard allowed, DataScannerViewController.isAvailable, let presenter,
                      presenter.viewIfLoaded?.window != nil, presenter.presentedViewController == nil else {
                    self.finish(.failure(.unavailable))
                    return
                }
                self.showScanner(from: presenter)
            }
        }
    }

    @objc func cancel() { finish(.failure(.cancelled)) }

    private func showScanner(from presenter: UIViewController) {
        let scanner = DataScannerViewController(recognizedDataTypes: [.barcode(symbologies: [.qr])],
            recognizesMultipleItems: true, isGuidanceEnabled: true, isHighlightingEnabled: true)
        scanner.delegate = self
        scanner.title = MobileLanguage.text(invite == nil ? "server_scan_title" : "desk_scan_title")
        addCancel(to: scanner)
        let modal = UINavigationController(rootViewController: scanner)
        modal.modalPresentationStyle = .fullScreen
        self.scanner = scanner
        self.modal = modal
        presenter.present(modal, animated: true) { [weak self, weak scanner] in
            guard let self, let scanner, self.scanner === scanner else { return }
            do { try scanner.startScanning() }
            catch { self.finish(.failure(.unavailable)) }
        }
    }

    private func addCancel(to view: UIViewController) {
        view.navigationItem.rightBarButtonItem = UIBarButtonItem(barButtonSystemItem: .cancel,
                                                                 target: self, action: #selector(cancel))
    }

    func dataScanner(_ dataScanner: DataScannerViewController, didAdd addedItems: [RecognizedItem],
                     allItems: [RecognizedItem]) {
        acceptScan(addedItems, from: dataScanner)
    }

    func dataScanner(_ dataScanner: DataScannerViewController, didUpdate updatedItems: [RecognizedItem],
                     allItems: [RecognizedItem]) {
        acceptScan(updatedItems, from: dataScanner)
    }

    func dataScanner(_ dataScanner: DataScannerViewController,
                     becameUnavailableWithError error: DataScannerViewController.ScanningUnavailable) {
        if scanner === dataScanner { finish(.failure(.unavailable)) }
    }

    private func acceptScan(_ items: [RecognizedItem], from source: DataScannerViewController) {
        guard scanner === source else { return }
        for item in items {
            guard case .barcode(let barcode) = item, let qr = barcode.payloadStringValue else { continue }
            if invite == nil {
                guard (try? ClockServer.localProfile(qr)) != nil else { continue }
                finish(.success(qr))
                return
            }
            guard let password = DeskPairingPacket.password(in: qr) else { continue }
            guard checkInvite() else { return }
            scanner = nil
            source.stopScanning()
            let progress = UIHostingController(rootView: ProgressView(MobileLanguage.text("desk_scan_sending")))
            progress.title = MobileLanguage.text("desk_scan_title")
            addCancel(to: progress)
            modal?.setViewControllers([progress], animated: false)
            joinHotspot(password: password)
            return
        }
    }

    private func joinHotspot(password: String) {
        guard let invite else { finish(.failure(.unavailable)); return }
        do { packet = try DeskPairingPacket(payload: invite.payload, password: password) }
        catch { finish(.failure(.portal)); return }
        let configuration = NEHotspotConfiguration(ssid: DeskPairingPacket.ssid, passphrase: password, isWEP: false)
        configuration.joinOnce = true
        Self.applyingHotspot = true
        setTimeout(45, failure: .hotspot)
        NEHotspotConfigurationManager.shared.apply(configuration) { [weak self] error in
            let failure = error as NSError?
            let code = failure.flatMap {
                $0.domain == NEHotspotConfigurationErrorDomain ? NEHotspotConfigurationError(rawValue: $0.code) : nil
            }
            let configured = error == nil || code == .alreadyAssociated
            Task { @MainActor in
                Self.applyingHotspot = false
                guard let self, self.reply != nil else {
                    // The system may finish joining after the app's timeout or cancel button.
                    if configured { Self.removeHotspot() }
                    return
                }
                guard configured else {
                    self.finish(.failure(code == .userDenied ? .cancelled : .hotspot))
                    return
                }
                self.hotspotConfigured = true
                self.waitForHotspot()
            }
        }
    }

    private func waitForHotspot() {
        worker = Task { [weak self] in
            while !Task.isCancelled {
                let network = await NEHotspotNetwork.fetchCurrent()
                guard !Task.isCancelled, let self, self.checkInvite() else { return }
                if let network, network.ssid == DeskPairingPacket.ssid {
                    self.connectToPortal(bssid: network.bssid)
                    return
                }
                try? await Task.sleep(for: .milliseconds(250))
            }
        }
    }

    private func connectToPortal(bssid: String) {
        setTimeout(25, failure: .portal)
        for host in ["192.168.4.1", "172.31.255.1"] {
            guard let gateway = IPv4Address(host) else { continue }
            let tcp = NWProtocolTCP.Options()
            tcp.connectionTimeout = 5
            let parameters = NWParameters(tls: nil, tcp: tcp)
            parameters.requiredInterfaceType = .wifi
            parameters.preferNoProxies = true
            let connection = NWConnection(to: .hostPort(host: .ipv4(gateway), port: .http), using: parameters)
            connections.append(connection)
            connection.stateUpdateHandler = { [weak self, weak connection] state in
                Task { @MainActor in
                    guard let self, let connection, self.connections.contains(where: { $0 === connection }) else { return }
                    switch state {
                    case .ready:
                        self.portalReady(connection, host: host, gateway: gateway, bssid: bssid)
                    case .failed, .cancelled:
                        self.connectionFailed(connection)
                    case .waiting where self.selected === connection:
                        self.finish(.failure(.portal))
                    default:
                        // Local Network permission can put an initial connection in .waiting until the user answers.
                        break
                    }
                }
            }
            connection.start(queue: .main)
        }
    }

    private func portalReady(_ connection: NWConnection, host: String, gateway: IPv4Address, bssid: String) {
        guard selected == nil, checkInvite() else { return }
        // Both desk portal addresses use a /24 AP subnet. Only send on its on-link route.
        guard let path = connection.currentPath, path.usesInterfaceType(.wifi),
              case .hostPort(host: .ipv4(let address), port: _)? = path.localEndpoint,
              address.rawValue.prefix(3) == gateway.rawValue.prefix(3) else {
            connectionFailed(connection)
            return
        }
        selected = connection
        for other in connections where other !== connection { other.cancel() }
        connections = [connection]
        worker = Task { [weak self, weak connection] in
            let network = await NEHotspotNetwork.fetchCurrent()
            guard !Task.isCancelled, let self, let connection, self.selected === connection,
                  self.checkInvite(), let packet = self.packet else { return }
            guard network?.ssid == DeskPairingPacket.ssid, network?.bssid == bssid else {
                self.finish(.failure(.hotspot))
                return
            }
            connection.send(content: packet.request(host: host), completion: .contentProcessed { [weak self, weak connection] error in
                Task { @MainActor in
                    guard let self, let connection, self.selected === connection else { return }
                    if error == nil { self.receive(from: connection) }
                    else { self.finish(.failure(.portal)) }
                }
            })
        }
    }

    private func connectionFailed(_ connection: NWConnection) {
        connections.removeAll { $0 === connection }
        connection.cancel()
        if selected === connection || connections.isEmpty { finish(.failure(.portal)) }
    }

    private func receive(from connection: NWConnection) {
        connection.receive(minimumIncompleteLength: 1, maximumLength: DeskPairingPacket.responseLimit + 1 - response.count) {
            [weak self, weak connection] data, _, complete, error in
            Task { @MainActor in
                guard let self, let connection, self.selected === connection, self.checkInvite(),
                      let packet = self.packet else { return }
                if let data { self.response.append(data) }
                do {
                    if try packet.verifiedResponse(self.response, complete: complete) {
                        self.finish(.success(""))
                    } else if error == nil {
                        self.receive(from: connection)
                    } else {
                        self.finish(.failure(.portal))
                    }
                } catch { self.finish(.failure(.portal)) }
            }
        }
    }

    private func checkInvite() -> Bool {
        guard reply != nil else { return false }
        guard let invite, invite.expires > Date() else { finish(.failure(.expired)); return false }
        guard scopeIsCurrent() else { finish(.failure(.unavailable)); return false }
        return true
    }

    private func setTimeout(_ limit: TimeInterval, failure: DeskPairingFailure) {
        timer?.cancel()
        let remaining = invite.map { max(0, $0.expires.timeIntervalSinceNow) } ?? .infinity
        let error = remaining <= limit ? .expired : failure
        timer = Task { [weak self] in
            do { try await Task.sleep(for: .seconds(min(remaining, limit))) }
            catch { return }
            self?.finish(.failure(error))
        }
    }

    private static func removeHotspot() {
        NEHotspotConfigurationManager.shared.removeConfiguration(forSSID: DeskPairingPacket.ssid)
    }

    private func finish(_ result: Result<String, DeskPairingFailure>) {
        guard let reply else { return }
        let mayHaveSent = selected != nil
        self.reply = nil
        timer?.cancel()
        timer = nil
        worker?.cancel()
        worker = nil
        scanner?.stopScanning()
        scanner = nil
        modal?.dismiss(animated: true)
        modal = nil
        connections.forEach { $0.cancel() }
        connections.removeAll()
        selected = nil
        packet = nil
        response = Data()
        if hotspotConfigured { Self.removeHotspot() }
        hotspotConfigured = false
        Self.active = nil
        reply.resume(with: result.mapError { mayHaveSent && $0 != .expired ? .portal : $0 })
    }
}
