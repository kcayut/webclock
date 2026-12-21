package org.webclock.mobile;

import android.app.Notification;
import android.app.NotificationChannel;
import android.app.NotificationManager;
import android.app.PendingIntent;
import android.app.Service;
import android.content.Context;
import android.content.Intent;
import android.media.AudioAttributes;
import android.media.MediaPlayer;
import android.media.RingtoneManager;
import android.net.Uri;
import android.os.Handler;
import android.os.IBinder;
import android.os.Looper;
import android.os.PowerManager;
import android.os.VibrationEffect;
import android.os.Vibrator;
import android.os.VibratorManager;
import org.json.JSONObject;

import java.util.LinkedHashMap;
import java.util.Map;

public final class Ringing extends Service {
    private static final String CHANNEL = "webclock-alarm";
    private static final int NOTIFICATION = 330;
    private static Ringing current;
    private final Map<String, JSONObject> alarms = new LinkedHashMap<>();
    private final Handler handler = new Handler(Looper.getMainLooper());
    private MediaPlayer audio;
    private Vibrator vibrator;
    private String playing;
    private final Runnable limit = () -> { alarms.remove(playing); update(); };

    @Override public void onCreate() {
        super.onCreate();
        current = this;
        vibrator = getSystemService(VibratorManager.class).getDefaultVibrator();
        var channel = new NotificationChannel(CHANNEL, MobileLanguage.localized(this).getString(R.string.alarm_channel), NotificationManager.IMPORTANCE_HIGH);
        channel.setSound(null, null);
        channel.enableVibration(false);
        channel.setLockscreenVisibility(Notification.VISIBILITY_PUBLIC);
        getSystemService(NotificationManager.class).createNotificationChannel(channel);
    }

    @Override public int onStartCommand(Intent intent, int flags, int start) {
        if (intent == null) { stopSelf(); return START_NOT_STICKY; }
        String id = intent.getStringExtra("id");
        String action = intent.getAction();
        if ("stop".equals(action) || "snooze".equals(action)) {
            finish(id, "snooze".equals(action));
            return START_NOT_STICKY;
        }
        try {
            JSONObject state = Journal.load(this);
            var entries = Journal.alarms(state);
            Countdown.addRing(state, entries);
            JSONObject alarm = entries.get(id);
            if (Wake.active(alarm) && Wake.signature(alarm).equals(intent.getStringExtra("signature"))) alarms.put(id, alarm);
        } catch (Exception ignored) { }
        if (alarms.isEmpty()) {
            startForeground(NOTIFICATION, notification(null, null));
            stopForeground(STOP_FOREGROUND_REMOVE);
            stopSelf();
        } else update();
        return START_NOT_STICKY;
    }

    private PendingIntent action(String type, String id) {
        return PendingIntent.getService(this, 0, new Intent(this, Ringing.class).setAction(type)
                .setData(Uri.parse("webclock://ring/" + type + "/" + id)).putExtra("id", id),
            PendingIntent.FLAG_UPDATE_CURRENT | PendingIntent.FLAG_IMMUTABLE);
    }

    private Notification notification(String id, JSONObject alarm) {
        var strings = MobileLanguage.localized(this);
        Notification.Builder builder = new Notification.Builder(this, CHANNEL)
            .setSmallIcon(android.R.drawable.ic_lock_idle_alarm).setCategory(Notification.CATEGORY_ALARM)
            .setContentTitle(MobileLanguage.alarmTitle(strings, alarm))
            .setOngoing(true);
        if (alarm == null) return builder.build();
        var show = PendingIntent.getActivity(this, 0, new Intent(this, RingActivity.class)
                .setFlags(Intent.FLAG_ACTIVITY_NEW_TASK | Intent.FLAG_ACTIVITY_SINGLE_TOP)
                .setData(Uri.parse("webclock://ring/show/" + id)), PendingIntent.FLAG_UPDATE_CURRENT | PendingIntent.FLAG_IMMUTABLE);
        builder.setContentText(alarm.optString("time")).setContentIntent(show).setFullScreenIntent(show, true);
        if (alarm.optInt("snooze") > 0) builder.addAction(new Notification.Action.Builder(null,
            strings.getString(R.string.snooze), action("snooze", id)).build());
        return builder.addAction(new Notification.Action.Builder(null, strings.getString(R.string.stop), action("stop", id)).build()).build();
    }

    private void update() {
        if (alarms.isEmpty()) {
            stopAudio();
            stopForeground(STOP_FOREGROUND_REMOVE);
            stopSelf();
            return;
        }
        var entry = alarms.entrySet().iterator().next();
        String id = entry.getKey();
        JSONObject alarm = entry.getValue();
        startForeground(NOTIFICATION, notification(id, alarm));
        if (!id.equals(playing)) {
            stopAudio();
            playing = id;
            Uri classic = Uri.parse("android.resource://" + getPackageName() + "/" + R.raw.classic);
            String sound = alarm.optString("sound");
            Uri selected = sound.equals("webclock") ? Uri.parse("android.resource://" + getPackageName() + "/" + R.raw.webclock) :
                sound.equals("classic") ? classic :
                RingtoneManager.getActualDefaultRingtoneUri(this, RingtoneManager.TYPE_ALARM);
            if (selected == null || !startAudio(selected)) startAudio(classic);
            if (alarm.optBoolean("vibrate")) {
                vibrator.vibrate(VibrationEffect.createWaveform(new long[]{0, 400, 650, 400, 1250}, 0),
                    new AudioAttributes.Builder().setUsage(AudioAttributes.USAGE_ALARM).build());
            }
            int minutes = alarm.optBoolean("timer") ? 5 : alarm.optInt("ring_duration_minutes", 10);
            handler.postDelayed(limit, minutes * 60_000L);
        }
    }

    private boolean startAudio(Uri uri) {
        MediaPlayer player = new MediaPlayer();
        try {
            player.setAudioAttributes(new AudioAttributes.Builder().setUsage(AudioAttributes.USAGE_ALARM)
                .setContentType(AudioAttributes.CONTENT_TYPE_SONIFICATION).build());
            player.setWakeMode(this, PowerManager.PARTIAL_WAKE_LOCK);
            player.setDataSource(this, uri);
            player.setLooping(true);
            player.prepare();
            player.start();
            audio = player;
            return true;
        } catch (Exception error) {
            player.release();
            return false;
        }
    }

    private void stopAudio() {
        handler.removeCallbacks(limit);
        if (audio != null) { audio.release(); audio = null; }
        if (vibrator != null) vibrator.cancel();
        playing = null;
    }

    static Map.Entry<String, JSONObject> next() {
        return current == null || current.alarms.isEmpty() ? null : current.alarms.entrySet().iterator().next();
    }

    static boolean finish(String id, boolean snooze) {
        if (current == null || !current.alarms.containsKey(id)) return false;
        if (snooze && !Wake.snooze(current, id, current.alarms.get(id))) return false;
        current.alarms.remove(id);
        current.update();
        return true;
    }

    static void checkCurrent(Context c, Map<String, JSONObject> desired) {
        if (current == null) return;
        if (current.alarms.entrySet().removeIf(entry ->
            !Wake.signature(entry.getValue()).equals(Wake.signature(desired.get(entry.getKey()))))) current.update();
    }

    @Override public void onDestroy() {
        stopAudio();
        if (current == this) current = null;
        super.onDestroy();
    }
    @Override public IBinder onBind(Intent intent) { return null; }
}
