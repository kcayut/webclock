import AlarmKit
import AppIntents
import CryptoKit
import Darwin
import Foundation
import SwiftUI

struct ClockStamp: Decodable {
    let wall: Double
    let mono: Double
    let boot: String

    private static let bootID: String = {
        var value = [CChar](repeating: 0, count: 64)
        var size = value.count
        let result = value.withUnsafeMutableBytes { buffer in
            sysctlbyname("kern.bootsessionuuid", buffer.baseAddress, &size, nil, 0)
        }
        // The sandbox may restrict the kernel boot UUID. Keep a stable monotonic anchor while this process is alive.
        return result == 0 && value.first != 0 ? String(cString: value) : UUID().uuidString
    }()
    private static let milliseconds: Double = {
        var info = mach_timebase_info_data_t()
        mach_timebase_info(&info)
        return Double(info.numer) / Double(info.denom) / 1_000_000
    }()
    static func now() -> Self {
        Self(wall: Date().timeIntervalSince1970 * 1000, mono: Double(mach_continuous_time()) * milliseconds, boot: bootID)
    }
    var reply: [String: Any] { ["wall": wall, "mono": mono, "boot": boot] }

    func elapsed(since start: Self) -> Double {
        max(0, !boot.isEmpty && boot == start.boot && mono >= start.mono ? mono - start.mono : wall - start.wall)
    }
}

struct PhoneJournal: Decodable {
    static func url() throws -> URL {
        try FileManager.default.url(for: .applicationSupportDirectory, in: .userDomainMask,
                                    appropriateFor: nil, create: true).appendingPathComponent("alarms.json")
    }

    static func read() throws -> Data? {
        let path = try url()
        do { return try Data(contentsOf: path) }
        catch let error as CocoaError where error.code == .fileReadNoSuchFile { return nil }
    }

    struct Countdown: Decodable {
        struct Run: Decodable {
            let id: UUID
            let durationMs: Double
            let start: ClockStamp

            func remaining(now: ClockStamp) -> TimeInterval { max(0, durationMs - now.elapsed(since: start)) / 1000 }
            var valid: Bool { durationMs >= 1 && durationMs <= 359_999_000 && start.wall > 0 && start.mono >= 0 }
        }
        let run: Run?
    }
    struct Tools: Decodable { let timer: Countdown? }
    let alarms: [PhoneAlarm]
    let tools: Tools?
    var run: Countdown.Run? { tools?.timer?.run }
    var valid: Bool { Set(alarms.map(\.id)).count == alarms.count && (run.map { item in
        item.valid && !alarms.contains { $0.id == item.id }
    } ?? true) }
}

struct PhoneAlarm: Codable, Equatable {
    let id: UUID
    let name: String
    let time: String
    let days: [Int]
    let date: String
    let phone: Bool
    let enabled: Bool
    let sound: String
    let snooze: Int
    var deleted: Bool?
    var skipDate: String?
    var skipHolidays: Bool?

    var active: Bool { phone && enabled && deleted != true }

    var schedule: Alarm.Schedule? {
        let parts = time.split(separator: ":").compactMap { Int($0) }
        guard parts.count == 2, (0..<24).contains(parts[0]), (0..<60).contains(parts[1]) else { return nil }
        if days.isEmpty {
            let formatter = DateFormatter()
            formatter.locale = Locale(identifier: "en_US_POSIX")
            formatter.calendar = Calendar(identifier: .gregorian)
            formatter.dateFormat = "yyyy-MM-dd HH:mm"
            guard let moment = formatter.date(from: date + " " + time) else { return nil }
            if skipHolidays == true && !Workdays.includes(moment, calendar: formatter.calendar) { return nil }
            return .fixed(moment)
        }
        let week: [Locale.Weekday] = [.monday, .tuesday, .wednesday, .thursday, .friday, .saturday, .sunday]
        let valid = days.filter { (1...7).contains($0) }
        guard !valid.isEmpty else { return nil }
        return .relative(.init(time: .init(hour: parts[0], minute: parts[1]), repeats: .weekly(valid.map { week[$0 - 1] })))
    }

    func schedules(now: Date) -> [(UUID, Alarm.Schedule)] {
        guard let schedule else { return [] }
        if skipHolidays == true, case let .relative(time) = schedule {
            return WorkdayDates.upcoming(now: now, hour: time.time.hour, minute: time.time.minute,
                                         weekdays: days, skip: skipDate).map { moment in
                let bytes = Array(SHA256.hash(data: Data("\(id):work:\(Int(moment.timeIntervalSince1970))".utf8)))
                let job = UUID(uuid: (bytes[0], bytes[1], bytes[2], bytes[3], bytes[4], bytes[5], bytes[6], bytes[7],
                                      bytes[8], bytes[9], bytes[10], bytes[11], bytes[12], bytes[13], bytes[14], bytes[15]))
                return (job, .fixed(moment))
            }
        }
        guard case let .relative(relative) = schedule, case let .weekly(weekdays) = relative.repeats, let skipDate else {
            return [(id, schedule)]
        }
        let calendar = Calendar(identifier: .gregorian)
        let formatter = DateFormatter()
        formatter.locale = Locale(identifier: "en_US_POSIX")
        formatter.calendar = calendar
        formatter.dateFormat = "yyyy-MM-dd"
        func occurrence(on day: Date) -> Date? {
            calendar.date(bySettingHour: relative.time.hour, minute: relative.time.minute, second: 0,
                          of: day, matchingPolicy: .nextTimePreservingSmallerComponents)
        }
        guard let day = formatter.date(from: skipDate), let skipped = occurrence(on: day), skipped > now else {
            return [(id, schedule)]
        }
        let week: [Locale.Weekday] = [.sunday, .monday, .tuesday, .wednesday, .thursday, .friday, .saturday]
        let weekday = week[calendar.component(.weekday, from: day) - 1]
        guard weekdays.contains(weekday) else { return [(id, schedule)] }
        let remaining = weekdays.filter { $0 != weekday }
        var jobs: [(UUID, Alarm.Schedule)] = remaining.isEmpty ? [] : [
            (id, .relative(.init(time: relative.time, repeats: .weekly(remaining))))
        ]
        // shortcut: AlarmKit has no date exception on a weekly schedule. Keep four backup weeks
        // for the skipped weekday until the next foreground or native dismiss restores the weekly schedule.
        for offset in 1...4 {
            guard let future = calendar.date(byAdding: .day, value: 7 * offset, to: day), let moment = occurrence(on: future) else { continue }
            let bytes = Array(SHA256.hash(data: Data("\(id):skip:\(skipDate):\(offset)".utf8)))
            let job = UUID(uuid: (bytes[0], bytes[1], bytes[2], bytes[3], bytes[4], bytes[5], bytes[6], bytes[7],
                                  bytes[8], bytes[9], bytes[10], bytes[11], bytes[12], bytes[13], bytes[14], bytes[15]))
            jobs.append((job, .fixed(moment)))
        }
        return jobs
    }

    func configuration(id: UUID, schedule: Alarm.Schedule) -> AlarmManager.AlarmConfiguration<ClockAlarmInfo> {
        let title = name.isEmpty ? MobileLanguage.alarm("alarm") : LocalizedStringResource(stringLiteral: name)
        let repeatButton = AlarmButton(text: MobileLanguage.alarm("snooze"), textColor: .white, systemImageName: "zzz")
        let stop = AlarmButton(text: MobileLanguage.alarm("stop"), textColor: .white, systemImageName: "stop.circle")
        let secondary = snooze > 0 ? repeatButton : nil
        let behavior: AlarmPresentation.Alert.SecondaryButtonBehavior? = snooze > 0 ? .countdown : nil
        let alert: AlarmPresentation.Alert
        if #available(iOS 26.1, *) {
            alert = .init(title: title, secondaryButton: secondary, secondaryButtonBehavior: behavior)
        } else {
            alert = .init(title: title, stopButton: stop, secondaryButton: secondary, secondaryButtonBehavior: behavior)
        }
        let presentation = AlarmPresentation(alert: alert, countdown: snooze > 0 ? .init(title: title) : nil)
        let attributes = AlarmAttributes(presentation: presentation,
            metadata: ClockAlarmInfo(name: name.isEmpty ? MobileLanguage.text("alarm") : name),
            tintColor: Color(red: 0.15, green: 0.38, blue: 0.35))
        let restore = (skipDate != nil || skipHolidays == true) && schedule != self.schedule ? RestoreWeeklyAlarm(id: id) : nil
        return .init(countdownDuration: snooze > 0 ? .init(preAlert: nil, postAlert: TimeInterval(snooze * 60)) : nil,
            schedule: schedule, attributes: attributes, stopIntent: restore,
            sound: sound == "webclock" ? .named("webclock.wav") :
                sound == "classic" ? .named("classic.caf") : .default)
    }
}

struct RestoreWeeklyAlarm: LiveActivityIntent {
    static let title = LocalizedStringResource("restore_weekly", defaultValue: "Restore weekly alarm")
    @Parameter(title: LocalizedStringResource("alarm_id", defaultValue: "Alarm identifier")) var alarmID: String

    init() {}
    init(id: UUID) { alarmID = id.uuidString }

    @MainActor
    func perform() async throws -> some IntentResult {
        _ = try await PhoneWake.status(stopped: UUID(uuidString: alarmID))
        return .result()
    }
}

@MainActor
enum PhoneWake {
    private static var running: Task<[String: Any], Error>?
    private static let receiptKey = "native-alarm-receipts"

    static func status(ask: Bool = false, stopped: UUID? = nil) async throws -> [String: Any] {
        let preceding = running
        let task = Task {
            if let preceding { _ = try? await preceding.value }
            return try await apply(state: PhoneJournal.read(), ask: ask, stopped: stopped)
        }
        running = task
        return try await task.value
    }

    private static func apply(state: Data?, ask: Bool, stopped: UUID?) async throws -> [String: Any] {
        let journal = try state.map { try JSONDecoder().decode(PhoneJournal.self, from: $0) }
        let entries = journal?.alarms ?? []
        let timer = journal?.run
        let manager = AlarmManager.shared
        if ask && manager.authorizationState == .notDetermined {
            _ = try await manager.requestAuthorization()
        } else if ask && manager.authorizationState == .denied,
                  let url = URL(string: UIApplication.openSettingsURLString) {
            await UIApplication.shared.open(url)
        }
        guard manager.authorizationState == .authorized else {
            return ["permission": entries.contains(where: \.active) || timer != nil ? "required" : "unasked",
                    "timer": timer == nil ? "idle" : "failed",
                    "items": Dictionary(uniqueKeysWithValues: entries.filter(\.active).map { ($0.id.uuidString.lowercased(), "failed") })]
        }
        let existing = Dictionary(uniqueKeysWithValues: try manager.alarms.map { ($0.id, $0) })
        let saved = UserDefaults.standard.data(forKey: receiptKey)
        var receipts = saved.flatMap { try? JSONDecoder().decode([UUID: PhoneAlarm].self, from: $0) } ?? [:]
        let wanted = Dictionary(uniqueKeysWithValues: entries.filter(\.active).map { ($0.id, $0) })
        let now = Date()
        var jobs: [UUID: (entry: PhoneAlarm, schedule: Alarm.Schedule)] = [:]
        var statuses = Dictionary(uniqueKeysWithValues: wanted.keys.map { ($0.uuidString.lowercased(), "armed") })
        for entry in wanted.values {
            let scheduled = entry.schedules(now: now)
            if scheduled.isEmpty { statuses[entry.id.uuidString.lowercased()] = "failed" }
            for (id, schedule) in scheduled { jobs[id] = (entry, schedule) }
        }
        var backupJobs: Set<UUID> = []
        var retained: Set<UUID> = []
        var stillRinging: Set<UUID> = []
        var timerCancellationFailed = false
        for (id, alarm) in existing where jobs[id] == nil && id != timer?.id {
            let owner = receipts[id]
            if let owner, id != owner.id, wanted[owner.id] == owner {
                backupJobs.insert(id)
                continue
            }
            do {
                try manager.cancel(id: id)
                receipts[id] = nil
            } catch {
                retained.insert(id)
                statuses[(owner?.id ?? id).uuidString.lowercased()] = "cancel_failed"
                if alarm.schedule == nil { timerCancellationFailed = true }
            }
        }
        let timerStatus = await reconcileCountdown(timer, existing: existing, cancellationFailed: timerCancellationFailed)
        func dateOf(_ schedule: Alarm.Schedule) -> Date {
            if case let .fixed(date) = schedule { return date }
            return .distantPast
        }
        for (id, job) in jobs.sorted(by: { dateOf($0.value.schedule) < dateOf($1.value.schedule) }) {
            let (entry, schedule) = job
            let key = entry.id.uuidString.lowercased()
            if case let .fixed(date) = schedule, date <= Date() {
                // A past one-shot may be in its AlarmKit-managed snooze or alert on re-open.
                if let known = existing[id], receipts[id] != entry, known.state != .alerting, known.state != .countdown {
                    try? manager.cancel(id: id)
                }
                statuses[key] = "expired"
                continue
            }
            do {
                if let current = existing[id], receipts[id] != entry || current.schedule != schedule {
                    if entry.skipDate != nil, receipts[id] == entry, current.state != .scheduled, stopped != id {
                        stillRinging.insert(entry.id)
                        continue
                    }
                    do { try cancel(manager, id: id) }
                    catch { statuses[key] = "cancel_failed"; continue }
                } else if existing[id] != nil {
                    continue
                }
                _ = try await manager.schedule(id: id, configuration: entry.configuration(id: id, schedule: schedule))
                receipts[id] = entry
                UserDefaults.standard.set(try JSONEncoder().encode(receipts), forKey: receiptKey)
            } catch {
                // Keep the desired configuration in the journal and make the unarmed state visible.
                if statuses[key] != "cancel_failed" { statuses[key] = "failed" }
            }
        }
        let currentBackups = backupJobs.isEmpty ? [] : try manager.alarms.filter { backupJobs.contains($0.id) }
        for alarm in currentBackups {
            let id = alarm.id
            guard let owner = receipts[id] else { continue }
            let key = owner.id.uuidString.lowercased()
            // Keep a ringing/snoozed backup and preserve future backups until the weekly replacement succeeds.
            let pending = alarm.state == .scheduled && (alarm.schedule.map(dateOf) ?? .distantPast) > Date()
            guard statuses[key] == "armed", !stillRinging.contains(owner.id), pending || stopped == id else {
                retained.insert(id)
                continue
            }
            do { try cancel(manager, id: id) }
            catch { retained.insert(id); statuses[key] = "cancel_failed" }
        }
        receipts = receipts.filter { jobs[$0.key] != nil || retained.contains($0.key) }
        UserDefaults.standard.set(try JSONEncoder().encode(receipts), forKey: receiptKey)
        return ["permission": "ok", "items": statuses, "timer": timerStatus, "timerId": timer?.id.uuidString.lowercased() ?? ""]
    }

    private static func cancel(_ manager: AlarmManager, id: UUID) throws {
        do { try manager.cancel(id: id) }
        catch {
            guard let remaining = try? manager.alarms, !remaining.contains(where: { $0.id == id }) else { throw error }
        }
    }

    private static func reconcileCountdown(_ timer: PhoneJournal.Countdown.Run?, existing: [UUID: Alarm],
                                           cancellationFailed: Bool) async -> String {
        guard let timer else { return cancellationFailed ? "cancel_failed" : "idle" }
        if existing[timer.id] != nil { return "armed" }
        let receiptKey = "native-countdown-receipt"
        let receipt = timer.id.uuidString
        let wasScheduled = UserDefaults.standard.string(forKey: receiptKey) == receipt
        let remaining = timer.remaining(now: ClockStamp.now())
        if remaining <= 0 { return wasScheduled ? "expired" : "failed" }
        if wasScheduled { return "stopped" }
        guard !cancellationFailed else { return "failed" }
        let title = MobileLanguage.alarm("timer_done")
        let alert: AlarmPresentation.Alert
        if #available(iOS 26.1, *) {
            alert = .init(title: title)
        } else {
            alert = .init(title: title, stopButton: AlarmButton(text: MobileLanguage.alarm("stop"), textColor: .white, systemImageName: "stop.circle"))
        }
        let presentation = AlarmPresentation(alert: alert, countdown: .init(title: MobileLanguage.alarm("countdown")))
        let attributes = AlarmAttributes(presentation: presentation, metadata: ClockAlarmInfo(name: MobileLanguage.text("countdown")),
                                         tintColor: Color(red: 0.15, green: 0.38, blue: 0.35))
        do {
            _ = try await AlarmManager.shared.schedule(id: timer.id, configuration: .timer(duration: remaining, attributes: attributes))
            UserDefaults.standard.set(receipt, forKey: receiptKey)
            return "armed"
        } catch {
            return "failed"
        }
    }
}
