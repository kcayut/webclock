import Foundation

// AlarmKit weekly alarms have no per-date holiday exclusions. Refresh this
// finite window when the app opens and when the Stop intent is delivered.
enum WorkdayDates {
    static func upcoming(now: Date, hour: Int, minute: Int, weekdays: [Int], skip: String?,
                         calendar: Calendar = Calendar(identifier: .gregorian)) -> [Date] {
        var dates: [Date] = []
        let start = calendar.startOfDay(for: now)
        for offset in 0...366 {
            guard let day = calendar.date(byAdding: .day, value: offset, to: start),
                  weekdays.contains((calendar.component(.weekday, from: day) + 5) % 7 + 1),
                  Workdays.includes(day, calendar: calendar),
                  let moment = calendar.date(bySettingHour: hour, minute: minute, second: 0, of: day,
                                             matchingPolicy: .nextTimePreservingSmallerComponents),
                  moment > now, calendar.isDate(moment, inSameDayAs: day) else { continue }
            let parts = calendar.dateComponents([.year, .month, .day], from: day)
            if String(format: "%04d-%02d-%02d", parts.year!, parts.month!, parts.day!) == skip { continue }
            dates.append(moment)
            if dates.count == 6 { break }
        }
        return dates
    }
}
