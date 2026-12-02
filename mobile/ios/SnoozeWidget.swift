import ActivityKit
import AlarmKit
import SwiftUI
import WidgetKit

@main
struct WebClockSnoozeWidget: Widget {
    var body: some WidgetConfiguration {
        ActivityConfiguration(for: AlarmAttributes<ClockAlarmInfo>.self) { context in
            HStack {
                Image(systemName: "alarm")
                Text(context.attributes.metadata?.name ?? "WebClock").lineLimit(1)
                Spacer()
                remaining(context.state)
            }
            .font(.headline)
            .padding()
            .activityBackgroundTint(Color(red: 0.10, green: 0.25, blue: 0.22))
            .foregroundStyle(.white)
        } dynamicIsland: { context in
            DynamicIsland {
                DynamicIslandExpandedRegion(.leading) { Image(systemName: "alarm") }
                DynamicIslandExpandedRegion(.center) { Text(context.attributes.metadata?.name ?? "WebClock").lineLimit(1) }
                DynamicIslandExpandedRegion(.trailing) { remaining(context.state) }
            } compactLeading: {
                Image(systemName: "alarm")
            } compactTrailing: {
                remaining(context.state).frame(width: 52)
            } minimal: {
                Image(systemName: "alarm")
            }
        }
    }

    @ViewBuilder private func remaining(_ state: AlarmPresentationState) -> some View {
        if case let .countdown(countdown) = state.mode {
            Text(timerInterval: countdown.startDate...max(countdown.startDate, countdown.fireDate), countsDown: true)
                .monospacedDigit()
                .multilineTextAlignment(.trailing)
                .lineLimit(1)
                .minimumScaleFactor(0.5)
        } else {
            Text(verbatim: MobileLanguage.text("alarm"))
        }
    }
}
