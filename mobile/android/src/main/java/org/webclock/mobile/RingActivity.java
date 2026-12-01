package org.webclock.mobile;

import android.app.Activity;
import android.graphics.Color;
import android.graphics.Typeface;
import android.os.Bundle;
import android.os.Handler;
import android.os.Looper;
import android.view.Gravity;
import android.widget.Button;
import android.widget.LinearLayout;
import android.widget.TextView;
import android.widget.Toast;

public final class RingActivity extends Activity {
    private final Handler handler = new Handler(Looper.getMainLooper());
    private String shown;
    private final Runnable observe = new Runnable() {
        @Override public void run() {
            draw();
            if (!isFinishing()) handler.postDelayed(this, 500);
        }
    };

    @Override protected void onCreate(Bundle state) {
        super.onCreate(state);
        setShowWhenLocked(true);
        setTurnScreenOn(true);
    }

    @Override protected void onResume() {
        super.onResume();
        handler.post(observe);
    }

    @Override protected void onPause() {
        handler.removeCallbacks(observe);
        super.onPause();
    }

    private void draw() {
        var item = Ringing.next();
        if (item == null) { finish(); return; }
        String id = item.getKey();
        if (id.equals(shown)) return;
        shown = id;
        var alarm = item.getValue();
        LinearLayout root = new LinearLayout(this);
        root.setOrientation(LinearLayout.VERTICAL);
        root.setGravity(Gravity.CENTER);
        root.setPadding(32, 24, 32, 24);
        root.setBackgroundColor(Color.rgb(24, 63, 54));
        TextView time = new TextView(this);
        time.setText(alarm.optString("time"));
        time.setTextSize(70);
        time.setTextColor(Color.WHITE);
        time.setTypeface(Typeface.create("sans-serif", Typeface.BOLD));
        root.addView(time);
        TextView name = new TextView(this);
        name.setText(alarm.optString("name"));
        name.setTextSize(24);
        name.setTextColor(Color.WHITE);
        name.setGravity(Gravity.CENTER);
        root.addView(name);
        if (alarm.optInt("snooze") > 0) {
            Button later = new Button(this);
            later.setText("稍後 " + alarm.optInt("snooze") + " 分鐘");
            later.setOnClickListener(v -> {
                if (Ringing.finish(id, true)) draw();
                else Toast.makeText(this, "無法設定稍後提醒", Toast.LENGTH_SHORT).show();
            });
            root.addView(later);
        }
        Button stop = new Button(this);
        stop.setText("停止");
        stop.setOnClickListener(v -> { Ringing.finish(id, false); draw(); });
        root.addView(stop);
        setContentView(root);
    }
}
