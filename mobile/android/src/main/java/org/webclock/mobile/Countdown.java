package org.webclock.mobile;

import android.app.AlarmManager;
import android.app.PendingIntent;
import android.content.Context;
import android.content.Intent;
import android.net.Uri;
import android.os.SystemClock;
import android.provider.Settings;
import org.json.JSONObject;

import java.util.Map;
import java.util.UUID;

final class Countdown {
    static final String FIRE = "org.webclock.mobile.TIMER";
    private static final long MAX_DURATION = 359_999_000L;

    private record Stamp(long wall, long mono, String boot) {}
    private record Run(String id, long duration, Stamp start) {
        long remaining(Stamp now) {
            long elapsed = !start.boot.isEmpty() && start.boot.equals(now.boot) && now.mono >= start.mono
                ? now.mono - start.mono : now.wall - start.wall;
            return Math.max(0, duration - Math.max(0, elapsed));
        }

        JSONObject ring() throws Exception {
            return new JSONObject().put("name", "計時結束").put("time", "00:00")
                .put("days", new org.json.JSONArray()).put("phone", true).put("enabled", true)
                .put("sound", "system").put("vibrate", true);
        }
    }

    private static Stamp now(Context c) {
        int bootCount;
        try { bootCount = Settings.Global.getInt(c.getContentResolver(), Settings.Global.BOOT_COUNT, -1); }
        catch (SecurityException restricted) { bootCount = -1; }
        return new Stamp(System.currentTimeMillis(), SystemClock.elapsedRealtime(), bootCount >= 0 ? Integer.toString(bootCount) : "");
    }

    static JSONObject clock(Context c) throws Exception {
        Stamp stamp = now(c);
        return new JSONObject().put("wall", stamp.wall).put("mono", stamp.mono).put("boot", stamp.boot);
    }

    private static Run read(JSONObject state) throws Exception {
        JSONObject tools = state == null ? null : state.optJSONObject("tools");
        JSONObject timer = tools == null ? null : tools.optJSONObject("timer");
        JSONObject run = timer == null ? null : timer.optJSONObject("run");
        if (run == null) return null;
        String id = run.getString("id");
        long duration = run.getLong("durationMs");
        JSONObject start = run.getJSONObject("start");
        Stamp stamp = new Stamp(start.getLong("wall"), start.getLong("mono"), start.getString("boot"));
        if (!UUID.fromString(id).toString().equals(id) || duration < 1 || duration > MAX_DURATION
            || stamp.wall < 1 || stamp.mono < 0) throw new IllegalArgumentException("invalid timer");
        return new Run(id, duration, stamp);
    }

    static void validate(JSONObject state, Map<String, JSONObject> alarms) throws Exception {
        Run run = read(state);
        if (run != null && alarms.containsKey(run.id)) throw new IllegalArgumentException("duplicate timer ID");
    }

    // Reuse the alarm presentation and audio while keeping timer scheduling separate from wall-clock alarms.
    static void addRing(JSONObject state, Map<String, JSONObject> entries) throws Exception {
        Run run = read(state);
        if (run != null) entries.put(run.id, run.ring());
    }

    private static android.content.SharedPreferences jobs(Context context) {
        return context.getSharedPreferences("countdown", Context.MODE_PRIVATE);
    }

    private static PendingIntent trigger(Context c, String id, int flags) {
        Intent fire = new Intent(c, WakeReceiver.class).setAction(FIRE)
            .setData(Uri.parse("webclock://timer/" + id)).putExtra("id", id);
        return PendingIntent.getBroadcast(c, 0, fire, PendingIntent.FLAG_IMMUTABLE | flags);
    }

    private static void disarm(Context c, String id) {
        if (id.isEmpty()) return;
        PendingIntent prior = trigger(c, id, PendingIntent.FLAG_NO_CREATE);
        if (prior != null) {
            c.getSystemService(AlarmManager.class).cancel(prior);
            prior.cancel();
        }
    }

    static String reconcile(Context c, JSONObject state, boolean exact, boolean reset) throws Exception {
        Run run = read(state);
        var jobs = jobs(c);
        String previous = jobs.getString("id", "");
        if (run == null || !run.id.equals(previous) || !exact) {
            disarm(c, previous);
            if (!previous.isEmpty() && !jobs.edit().clear().commit()) throw new ClockServer.Failure("storage");
        }
        if (run == null) return "idle";
        Stamp now = now(c);
        boolean sameBoot = run.id.equals(previous) && now.boot.equals(jobs.getString("boot", ""));
        long left = run.remaining(now);
        if (left == 0) return sameBoot && exact ? "expired" : "failed";
        if (sameBoot && jobs.getBoolean("fired", false)) return "expired";
        if (!exact) return "failed";
        if (!reset && sameBoot && trigger(c, run.id, PendingIntent.FLAG_NO_CREATE) != null) return "armed";

        AlarmManager manager = c.getSystemService(AlarmManager.class);
        try {
            manager.setExactAndAllowWhileIdle(AlarmManager.ELAPSED_REALTIME_WAKEUP, now.mono + left,
                trigger(c, run.id, PendingIntent.FLAG_UPDATE_CURRENT));
        } catch (SecurityException denied) {
            disarm(c, run.id);
            return "failed";
        }
        if (!jobs.edit().putString("id", run.id).putString("boot", now.boot).putBoolean("fired", false).commit()) {
            disarm(c, run.id);
            throw new ClockServer.Failure("storage");
        }
        return "armed";
    }

    static void fire(Context c, Intent intent) throws Exception {
        JSONObject state = Journal.load(c);
        Run run = read(state);
        String id = intent.getStringExtra("id");
        var jobs = jobs(c);
        if (run == null || !run.id.equals(id) || !run.id.equals(jobs.getString("id", "")) || jobs.getBoolean("fired", false)) return;
        Stamp now = now(c);
        if (run.remaining(now) > 0) {
            reconcile(c, state, c.getSystemService(AlarmManager.class).canScheduleExactAlarms(), true);
            return;
        }
        if (!now.boot.equals(jobs.getString("boot", ""))) return;
        if (jobs.edit().putBoolean("fired", true).commit()) Wake.startRinging(c, run.id, run.ring());
    }
}
