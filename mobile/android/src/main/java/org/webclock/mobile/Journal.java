package org.webclock.mobile;

import android.content.Context;
import android.util.AtomicFile;
import org.json.JSONArray;
import org.json.JSONObject;

import java.io.File;
import java.io.FileNotFoundException;
import java.io.FileOutputStream;
import java.nio.charset.StandardCharsets;
import java.util.LinkedHashMap;
import java.util.Map;
import java.util.UUID;

final class Journal {
    private static AtomicFile file(Context c) {
        return new AtomicFile(new File(c.getFilesDir(), "alarms.json"));
    }

    static synchronized JSONObject load(Context c) throws Exception {
        try {
            return new JSONObject(new String(file(c).readFully(), StandardCharsets.UTF_8));
        } catch (FileNotFoundException absent) {
            return null;
        }
    }

    static Map<String, JSONObject> alarms(JSONObject state) throws Exception {
        Map<String, JSONObject> items = new LinkedHashMap<>();
        if (state == null) return items;
        JSONArray rows = state.getJSONArray("alarms");
        for (int i = 0; i < rows.length(); i++) {
            JSONObject alarm = rows.getJSONObject(i);
            String id = alarm.getString("id");
            if (!UUID.fromString(id).toString().equals(id) || items.put(id, alarm) != null) {
                throw new IllegalArgumentException("invalid alarm ID");
            }
            if (!alarm.getString("time").matches("([01][0-9]|2[0-3]):[0-5][0-9]")) {
                throw new IllegalArgumentException("invalid alarm time");
            }
            alarm.getJSONArray("days");
            if (alarm.has("ring_duration_minutes")) {
                Object minutes = alarm.get("ring_duration_minutes");
                if (!(minutes instanceof Integer value) || value < 1 || value > 60) {
                    throw new IllegalArgumentException("invalid alarm ring duration");
                }
            }
        }
        return items;
    }

    static synchronized void save(Context c, JSONObject state) throws Exception {
        Countdown.validate(state, alarms(state));
        AtomicFile target = file(c);
        FileOutputStream output = target.startWrite();
        try {
            output.write(state.toString().getBytes(StandardCharsets.UTF_8));
            target.finishWrite(output);
        } catch (Exception error) {
            target.failWrite(output);
            throw error;
        }
    }
}
