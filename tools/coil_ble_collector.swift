import CoreBluetooth
import Foundation

final class Collector: NSObject, CBCentralManagerDelegate, CBPeripheralDelegate {
    private let serviceID = CBUUID(string: "53D37D0E-2D3A-4569-B77B-B89A6C2A6503")
    private let characteristicID = CBUUID(string: "53D37D0E-2D3A-4569-B77B-B89A6C2A6504")
    private let peerID: UUID?
    private var manager: CBCentralManager!
    private var connectedPeer: CBPeripheral?
    private var discoveredCount = 0
    private var deadline: DispatchWorkItem?
    private var payloads: [Data] = []
    private var frames: [Data] = []
    private var frameIndex = 0
    private var readingResult = false
    private var finished = false
    private var readingFailure = false
    private let logFile: FileHandle? = {
        let path = FileManager.default.homeDirectoryForCurrentUser
            .appendingPathComponent("Library/Logs/CoilBluetoothCollector.log")
        let manager = FileManager.default
        if !manager.fileExists(atPath: path.path) {
            manager.createFile(atPath: path.path, contents: nil, attributes: [.posixPermissions: 0o600])
        }
        guard let file = try? FileHandle(forWritingTo: path) else { return nil }
        _ = try? file.seekToEnd()
        return file
    }()

    init(payloads: [Data], peerID: UUID?) {
        self.peerID = peerID
        self.payloads = payloads
        super.init()
        manager = CBCentralManager(delegate: self, queue: .main)
    }

    private func scan() {
        guard manager.state == .poweredOn, !finished else { return }
        if let peerID, let peer = manager.retrievePeripherals(withIdentifiers: [peerID]).first {
            connect(peer)
            return
        }
        manager.scanForPeripherals(withServices: nil, options: [CBCentralManagerScanOptionAllowDuplicatesKey: true])
        report("Scanning for Coil OS diagnostics")
    }

    func centralManagerDidUpdateState(_ central: CBCentralManager) {
        if central.state == .poweredOn {
            scan()
        } else {
            report("Bluetooth state: \(central.state.rawValue)")
        }
    }

    func centralManager(_ central: CBCentralManager, didDiscover peripheral: CBPeripheral,
                        advertisementData: [String: Any], rssi RSSI: NSNumber) {
        discoveredCount += 1
        if discoveredCount == 1 || discoveredCount % 20 == 0 {
            report("Observed \(discoveredCount) Bluetooth advertisers")
        }
        let services = (advertisementData[CBAdvertisementDataServiceUUIDsKey] as? [CBUUID] ?? [])
            + (advertisementData[CBAdvertisementDataOverflowServiceUUIDsKey] as? [CBUUID] ?? [])
        guard connectedPeer == nil, services.contains(serviceID),
              peerID == nil || peripheral.identifier == peerID else { return }
        report("Discovered Coil diagnostic service \(peripheral.identifier)")
        connect(peripheral)
    }

    private func connect(_ peripheral: CBPeripheral) {
        connectedPeer = peripheral
        peripheral.delegate = self
        manager.stopScan()
        manager.connect(peripheral)
        let timeout = DispatchWorkItem { [weak self, weak peripheral] in
            guard let self, let peripheral, self.connectedPeer == peripheral else { return }
            self.report("Coil diagnostic connection timed out")
            self.manager.cancelPeripheralConnection(peripheral)
        }
        deadline = timeout
        DispatchQueue.main.asyncAfter(deadline: .now() + (payloads.isEmpty ? 10 : 45), execute: timeout)
    }

    func centralManager(_ central: CBCentralManager, didConnect peripheral: CBPeripheral) {
        report("Connected to Coil diagnostic service")
        peripheral.discoverServices([serviceID])
    }

    func centralManager(_ central: CBCentralManager, didFailToConnect peripheral: CBPeripheral,
                        error: Error?) {
        report("Bluetooth connection failed: \(String(describing: error))")
        reconnect()
    }

    func centralManager(_ central: CBCentralManager, didDisconnectPeripheral peripheral: CBPeripheral,
                        error: Error?) {
        reconnect()
    }

    func peripheral(_ peripheral: CBPeripheral, didDiscoverServices error: Error?) {
        guard error == nil, let service = peripheral.services?.first(where: { $0.uuid == serviceID }) else {
            report("Coil diagnostic service discovery failed: \(String(describing: error))")
            manager.cancelPeripheralConnection(peripheral)
            return
        }
        peripheral.discoverCharacteristics([characteristicID], for: service)
    }

    func peripheral(_ peripheral: CBPeripheral, didDiscoverCharacteristicsFor service: CBService,
                    error: Error?) {
        guard error == nil, let characteristic = service.characteristics?
            .first(where: { $0.uuid == characteristicID }) else {
            report("Coil diagnostic characteristic discovery failed: \(String(describing: error))")
            manager.cancelPeripheralConnection(peripheral)
            return
        }
        if payloads.isEmpty {
            peripheral.readValue(for: characteristic)
        } else if characteristic.properties.contains(.write) {
            startUpload(peripheral, characteristic)
        } else {
            report("This Coil boot exposes a read-only diagnostic service")
            manager.cancelPeripheralConnection(peripheral)
        }
    }

    private func startUpload(_ peripheral: CBPeripheral, _ characteristic: CBCharacteristic) {
        let payload = payloads[0]
        frames = [Data([1, UInt8(payload.count & 255), UInt8(payload.count >> 8)])]
        for offset in stride(from: 0, to: payload.count, by: 17) {
            var chunk = Data([2, UInt8(offset & 255), UInt8(offset >> 8)])
            chunk.append(payload[offset..<min(offset + 17, payload.count)])
            frames.append(chunk)
        }
        frames.append(Data([3]))
        frames.append(Data([4]))
        frameIndex = 0
        peripheral.writeValue(frames[0], for: characteristic, type: .withResponse)
    }

    func peripheral(_ peripheral: CBPeripheral, didWriteValueFor characteristic: CBCharacteristic,
                    error: Error?) {
        guard error == nil else {
            let operation = frames[frameIndex].first ?? 0
            report("Live probe operation \(operation) failed: \(String(describing: error))")
            readingFailure = true
            finished = true
            peripheral.readValue(for: characteristic)
            return
        }
        frameIndex += 1
        if frameIndex == frames.count {
            readingResult = true
            peripheral.readValue(for: characteristic)
        } else {
            peripheral.writeValue(frames[frameIndex], for: characteristic, type: .withResponse)
        }
    }

    func peripheral(_ peripheral: CBPeripheral, didUpdateValueFor characteristic: CBCharacteristic,
                    error: Error?) {
        if error == nil, characteristic.uuid == characteristicID, let data = characteristic.value {
            report("Received \(data.count) bytes of Coil diagnostics")
            if payloads.isEmpty || readingFailure { finished = true }
            let printable = Data(data.map { $0 == 10 || (32...126).contains($0) ? $0 : 63 })
            try? logFile?.write(contentsOf: printable)
            if readingResult {
                readingResult = false
                let lines = String(decoding: printable, as: UTF8.self).split(separator: "\n")
                if let result = lines.last, result.count == 16, UInt64(result, radix: 16) != nil {
                    report("Live probe returned \(result)")
                    payloads.removeFirst()
                    if !payloads.isEmpty {
                        startUpload(peripheral, characteristic)
                        return
                    }
                    finished = true
                } else {
                    report("Live probe result missing")
                }
            }
        } else {
            report("Coil diagnostic read failed: \(String(describing: error))")
        }
        manager.cancelPeripheralConnection(peripheral)
    }

    private func reconnect() {
        deadline?.cancel()
        deadline = nil
        connectedPeer = nil
        readingResult = false
        DispatchQueue.main.asyncAfter(deadline: .now() + 1) { [weak self] in self?.scan() }
    }

    private func report(_ message: String) {
        try? logFile?.write(contentsOf: Data((message + "\n").utf8))
    }
}

var arguments = Array(CommandLine.arguments.dropFirst())
var peerID: UUID?
if arguments.first == "--peer" {
    guard arguments.count >= 2, let identifier = UUID(uuidString: arguments[1]) else {
        throw CocoaError(.fileReadCorruptFile)
    }
    peerID = identifier
    arguments.removeFirst(2)
}
let payloads = try arguments.map { path in
    let bytes = try Data(contentsOf: URL(fileURLWithPath: path))
    guard (1...4096).contains(bytes.count) else {
        throw CocoaError(.fileReadCorruptFile, userInfo: [NSFilePathErrorKey: path])
    }
    return bytes
}
let collector = Collector(payloads: payloads, peerID: peerID)
withExtendedLifetime(collector) { RunLoop.main.run() }
