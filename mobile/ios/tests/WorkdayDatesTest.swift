import Foundation

@main
struct WorkdayDatesTest {
    static func main() {
        var calendar = Calendar(identifier: .gregorian)
        calendar.timeZone = TimeZone(identifier: "Asia/Taipei")!
        let before = calendar.date(from: DateComponents(year: 2026, month: 12, day: 24))!
        let dates = WorkdayDates.upcoming(now: before, hour: 7, minute: 0, weekdays: [5],
                                         skip: "2027-01-08", calendar: calendar)
        precondition(dates.count == 6)
        precondition(dates.first == calendar.date(from: DateComponents(year: 2027, month: 1, day: 15, hour: 7)))
        precondition(Workdays.includes(calendar.date(from: DateComponents(year: 2025, month: 2, day: 8))!, calendar: calendar))
        print("Taiwan workday window passed")
    }
}
