package org.webclock.mobile;

import android.Manifest;
import android.app.AlarmManager;
import android.app.NotificationManager;
import android.app.PendingIntent;
import android.content.Context;
import android.content.Intent;
import android.content.pm.PackageManager;
import android.net.Uri;
import android.os.Build;
import org.json.JSONArray;
import org.json.JSONObject;

import java.time.LocalDate;
import java.time.LocalTime;
import java.time.ZoneId;
import java.time.ZonedDateTime;
import java.util.Map;

final class Wake {
    static final String FIRE = "org.webclock.mobile.FIRE";

    private static android.content.SharedPreferences jobs(Context c) {
        return c.getSharedPreferences("wake", Context.MODE_PRIVATE);
    }

    static boolean active(JSONObject item) {
        return item != null && item.optBoolean("phone") && item.optBoolean("enabled") && !item.optBoolean("deleted");
    }

    static String signature(JSONObject item) {
        if (!active(item)) return "";
        JSONArray fields = new JSONArray().put(item.optString("name")).put(item.optString("time")).put(item.optJSONArray("days"))
            .put(item.optString("date")).put(item.optString("sound")).put(item.optInt("snooze")).put(item.optBoolean("vibrate"));
        if (!item.optString("skipDate").isEmpty()) fields.put(item.optString("skipDate"));
        if (item.optBoolean("skipHolidays")) fields.put(true);
        return fields.toString();
    }

    static long next(JSONObject item, ZonedDateTime now) {
        LocalTime time = LocalTime.parse(item.optString("time"));
        JSONArray days = item.optJSONArray("days");
        boolean workdays = item.optBoolean("skipHolidays");
        if (days.length() == 0) {
            if (item.optString("date").isEmpty()) return 0;
            ZonedDateTime date = LocalDate.parse(item.optString("date")).atTime(time).atZone(now.getZone());
            return date.isAfter(now) && (!workdays || Workdays.includes(date.toLocalDate())) ? date.toInstant().toEpochMilli() : 0;
        }
        String skipped = item.optString("skipDate");
        for (int i = 0; i <= (workdays ? 366 : 14); i++) {
            LocalDate date = now.toLocalDate().plusDays(i);
            if (date.toString().equals(skipped) || (workdays && !Workdays.includes(date))) continue;
            ZonedDateTime candidate = date.atTime(time).atZone(now.getZone());
            if (!candidate.isAfter(now)) continue;
            for (int day = 0; day < days.length(); day++) {
                if (days.optInt(day) == date.getDayOfWeek().getValue()) return candidate.toInstant().toEpochMilli();
            }
        }
        return 0;
    }

    private static PendingIntent trigger(Context c, String id, String type, long at, String signature, int flags) {
        Intent fire = new Intent(c, WakeReceiver.class).setAction(FIRE)
            .setData(Uri.parse("webclock://wake/" + type + "/" + id))
            .putExtra("id", id).putExtra("type", type).putExtra("at", at).putExtra("signature", signature);
        return PendingIntent.getBroadcast(c, 0, fire, PendingIntent.FLAG_IMMUTABLE | flags);
    }

    private static void cancel(Context c, String id, String type) {
        PendingIntent prior = trigger(c, id, type, 0, "", PendingIntent.FLAG_NO_CREATE);
        if (prior != null) {
            c.getSystemService(AlarmManager.class).cancel(prior);
            prior.cancel();
        }
    }

    private static void arm(Context c, String id, String type, long at, String signature) {
        AlarmManager manager = c.getSystemService(AlarmManager.class);
        PendingIntent show = PendingIntent.getActivity(c, 0, new Intent(c, ClockActivity.class), PendingIntent.FLAG_IMMUTABLE);
        manager.setAlarmClock(new AlarmManager.AlarmClockInfo(at, show),
            trigger(c, id, type, at, signature, PendingIntent.FLAG_UPDATE_CURRENT));
    }

    static JSONObject reconcile(Context c) throws Exception { return reconcile(c, false); }

    static JSONObject reconcile(Context c, boolean reset) throws Exception {
        var manager = c.getSystemService(AlarmManager.class);
        boolean exact = manager.canScheduleExactAlarms();
        JSONObject state = Journal.load(c);
        Map<String, JSONObject> alarms = Journal.alarms(state);
        var old = jobs(c);
        var edit = old.edit();
        ZonedDateTime now = ZonedDateTime.now();
        JSONObject items = new JSONObject();
        for (String key : old.getAll().keySet()) {
            if (!key.startsWith("sig:")) continue;
            String id = key.substring(4);
            if (!active(alarms.get(id))) {
                cancel(c, id, "normal");
                cancel(c, id, "snooze");
                edit.remove(key).remove("normal:" + id).remove("snooze:" + id);
            }
        }
        for (var entry : alarms.entrySet()) {
            String id = entry.getKey();
            JSONObject item = entry.getValue();
            if (!active(item)) continue;
            String sig = signature(item);
            boolean changed = !old.getString("sig:" + id, "").equals(sig);
            if (changed || !exact) {
                cancel(c, id, "snooze");
                edit.remove("snooze:" + id);
            } else if (reset && old.getLong("snooze:" + id, 0) > System.currentTimeMillis()) {
                arm(c, id, "snooze", old.getLong("snooze:" + id, 0), sig);
            }
            long current = old.getLong("normal:" + id, 0);
            long target = next(item, now);
            if (!reset && !changed && exact && current > 0 && current <= System.currentTimeMillis() &&
                System.currentTimeMillis() - current < 180_000) {
                // A queued system broadcast still owns this occurrence.
                items.put(id, "armed");
                continue;
            }
            if (target <= 0 || !exact) {
                cancel(c, id, "normal");
                edit.remove("normal:" + id);
                items.put(id, exact ? "expired" : "failed");
                continue;
            }
            try {
                if (reset || changed || current != target || trigger(c, id, "normal", 0, "", PendingIntent.FLAG_NO_CREATE) == null) {
                    arm(c, id, "normal", target, sig);
                }
                edit.putString("sig:" + id, sig).putLong("normal:" + id, target);
                items.put(id, "armed");
            } catch (SecurityException unavailable) {
                items.put(id, "failed");
            }
        }
        if (!edit.commit()) throw new ClockServer.Failure("storage");
        String timer = Countdown.reconcile(c, state, exact, reset);
        boolean enabled = alarms.values().stream().anyMatch(Wake::active) || timer.equals("armed") || timer.equals("failed");
        Countdown.addRing(state, alarms);
        Ringing.checkCurrent(c, alarms);
        String permission = "ok";
        if (enabled) {
            if (!exact) permission = "required";
            else if (Build.VERSION.SDK_INT >= 33 && c.checkSelfPermission(Manifest.permission.POST_NOTIFICATIONS)
                != PackageManager.PERMISSION_GRANTED) permission = "notification";
            else if (Build.VERSION.SDK_INT >= 34 && !c.getSystemService(NotificationManager.class).canUseFullScreenIntent()) permission = "fullscreen";
        }
        return new JSONObject().put("permission", permission).put("items", items).put("timer", timer);
    }

    static void startRinging(Context c, String id, JSONObject alarm) {
        c.startForegroundService(new Intent(c, Ringing.class).putExtra("id", id)
            .putExtra("signature", signature(alarm)));
    }

    static void fire(Context c, Intent intent) throws Exception {
        String id = intent.getStringExtra("id");
        String type = intent.getStringExtra("type");
        long at = intent.getLongExtra("at", 0);
        if (id == null || type == null || at <= 0 || jobs(c).getLong(type + ":" + id, 0) != at) return;
        JSONObject alarm = Journal.alarms(Journal.load(c)).get(id);
        boolean ready = active(alarm) && signature(alarm).equals(intent.getStringExtra("signature"));
        if (!jobs(c).edit().remove(type + ":" + id).commit()) return;
        try {
            if (ready && System.currentTimeMillis() - at < 180_000) {
                startRinging(c, id, alarm);
            }
        } finally { reconcile(c); }
    }

    static boolean snooze(Context c, String id, JSONObject alarm) {
        int minutes = alarm.optInt("snooze");
        if (minutes <= 0 || !active(alarm)) return false;
        long at = System.currentTimeMillis() + minutes * 60_000L;
        String sig = signature(alarm);
        try {
            arm(c, id, "snooze", at, sig);
            if (jobs(c).edit().putString("sig:" + id, sig).putLong("snooze:" + id, at).commit()) return true;
        } catch (SecurityException ignored) { }
        cancel(c, id, "snooze");
        return false;
    }
}
