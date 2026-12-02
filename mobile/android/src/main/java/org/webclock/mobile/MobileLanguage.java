package org.webclock.mobile;

import android.app.LocaleManager;
import android.content.Context;
import android.content.res.Configuration;
import android.content.res.Resources;
import android.os.Build;
import android.os.LocaleList;
import org.json.JSONObject;

import java.util.Locale;

final class MobileLanguage {
    private static Locale selected(Context context) {
        LocaleList locales = Build.VERSION.SDK_INT >= 33 ? context.getSystemService(LocaleManager.class).getSystemLocales()
            : Resources.getSystem().getConfiguration().getLocales();
        String primary = locales.isEmpty() ? "" : locales.get(0).getLanguage();
        return Locale.forLanguageTag(switch (primary) {
            case "zh" -> "zh-Hant";
            case "ja" -> "ja";
            default -> "en";
        });
    }

    static Context localized(Context context) {
        Configuration settings = new Configuration(context.getResources().getConfiguration());
        settings.setLocales(new LocaleList(selected(context)));
        return context.createConfigurationContext(settings);
    }

    static JSONObject appearance(Context context) throws Exception {
        return new JSONObject().put("language", selected(context).toLanguageTag())
            .put("textScale", context.getResources().getConfiguration().fontScale);
    }

    static String alarmTitle(Context strings, JSONObject alarm) {
        if (alarm != null && alarm.optBoolean("timer")) return strings.getString(R.string.timer_done);
        String name = alarm == null ? "" : alarm.optString("name");
        return name.isEmpty() ? strings.getString(R.string.alarm) : name;
    }
}
