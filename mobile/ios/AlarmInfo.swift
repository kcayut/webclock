import AlarmKit
import Foundation

struct ClockAlarmInfo: AlarmMetadata {
    let name: String
}

enum MobileLanguage {
    static var selected: String {
        switch Locale.preferredLanguages.first?.lowercased().split(whereSeparator: { $0 == "-" || $0 == "_" }).first {
        case "zh": "zh-Hant"
        case "ja": "ja"
        default: "en"
        }
    }

    static func text(_ key: String) -> String {
        let bundle = Bundle.main.path(forResource: selected, ofType: "lproj").flatMap(Bundle.init(path:)) ?? .main
        return bundle.localizedString(forKey: key, value: nil, table: nil)
    }

    static func alarm(_ key: String) -> LocalizedStringResource {
        LocalizedStringResource(stringLiteral: text(key))
    }
}
