package org.webclock.mobile;

import android.Manifest;
import android.app.Activity;
import android.app.AlarmManager;
import android.app.NotificationManager;
import android.content.ActivityNotFoundException;
import android.content.Intent;
import android.content.pm.PackageManager;
import android.graphics.Color;
import android.net.Uri;
import android.os.Build;
import android.os.Bundle;
import android.provider.Settings;
import android.view.WindowInsets;
import android.webkit.JavascriptInterface;
import android.webkit.WebResourceRequest;
import android.webkit.WebView;
import android.webkit.WebViewClient;
import android.widget.FrameLayout;
import org.json.JSONObject;

import java.util.concurrent.ExecutorService;
import java.util.concurrent.Executors;

public final class ClockActivity extends Activity {
    private static final String ENTRY = "file:///android_asset/index.html";
    private static final String SERVER_DOWNLOADS = "https://github.com/kcayut/webclock/releases/latest";
    private static final String SERVER_SOURCE = "https://github.com/kcayut/webclock/blob/main/doc/development/source-installation.md#source-install";
    private final ExecutorService executor = Executors.newSingleThreadExecutor();
    private WebView web;
    private ClockServer server;

    @Override public void onCreate(Bundle saved) {
        super.onCreate(saved);
        server = new ClockServer(getApplicationContext());
        FrameLayout root = new FrameLayout(this);
        boolean night = (getResources().getConfiguration().uiMode & 0x30) == 0x20;
        int background = Color.parseColor(night ? "#1A2421" : "#F6F7F1");
        root.setBackgroundColor(background);
        getWindow().setDecorFitsSystemWindows(false);
        root.setOnApplyWindowInsetsListener((v, insets) -> {
            var safe = insets.getInsets(WindowInsets.Type.systemBars() | WindowInsets.Type.displayCutout() | WindowInsets.Type.ime());
            v.setPadding(safe.left, safe.top, safe.right, safe.bottom);
            return WindowInsets.CONSUMED;
        });
        web = new WebView(this);
        web.setBackgroundColor(background);
        web.getSettings().setJavaScriptEnabled(true);
        web.getSettings().setTextZoom(100);
        web.getSettings().setAllowFileAccess(false);
        web.getSettings().setAllowContentAccess(false);
        web.getSettings().setBlockNetworkLoads(true);
        web.getSettings().setSupportMultipleWindows(false);
        web.setWebViewClient(new WebViewClient() {
            @Override public boolean shouldOverrideUrlLoading(WebView view, WebResourceRequest request) {
                Uri url = request.getUrl();
                if (request.isForMainFrame() && request.hasGesture() &&
                        (SERVER_DOWNLOADS.equals(url.toString()) || SERVER_SOURCE.equals(url.toString()))) {
                    try {
                        startActivity(new Intent(Intent.ACTION_VIEW, url).addCategory(Intent.CATEGORY_BROWSABLE));
                    } catch (ActivityNotFoundException ignored) {
                        // The bundled QR code is also available without a browser.
                    }
                    return true;
                }
                return !request.isForMainFrame() || !ENTRY.equals(url.toString());
            }
        });
        web.addJavascriptInterface(new Bridge(), "WC");
        root.addView(web, new FrameLayout.LayoutParams(-1, -1));
        setContentView(root);
        web.loadUrl(ENTRY);
    }

    @Override protected void onResume() {
        super.onResume();
        if (web != null) web.evaluateJavascript("window.clockResume?.()", null);
    }

    @Override public void onBackPressed() {
        web.evaluateJavascript("window.clockBack?.() ?? false", result -> {
            if (!"true".equals(result)) super.onBackPressed();
        });
    }

    @Override public void onRequestPermissionsResult(int request, String[] grants, int[] results) {
        super.onRequestPermissionsResult(request, grants, results);
        if (web != null) web.evaluateJavascript("window.clockResume?.()", null);
    }

    @Override protected void onDestroy() {
        executor.shutdown();
        web.removeJavascriptInterface("WC");
        web.destroy();
        web = null;
        super.onDestroy();
    }

    private final class Bridge {
        @JavascriptInterface public void postMessage(String raw) {
            if (raw == null || raw.length() > 8_000_000) return;
            try {
                JSONObject args = new JSONObject(raw);
                int id = args.getInt("id");
                switch (args.getString("op")) {
                    case "link", "api", "unlink" -> executor.execute(() -> {
                        try {
                            Object result = switch (args.getString("op")) {
                                case "link" -> server.link(args);
                                case "api" -> server.request(args);
                                default -> { server.unlink(); yield null; }
                            };
                            reply(id, result);
                        }
                        catch (Exception error) { failure(id, error); }
                    });
                    default -> runOnUiThread(() -> {
                        try {
                            Object result = switch (args.getString("op")) {
                                case "load" -> Journal.load(ClockActivity.this);
                                case "appearance" -> MobileLanguage.appearance(ClockActivity.this);
                                case "save" -> {
                                    Journal.save(ClockActivity.this, args.getJSONObject("state"));
                                    if (!args.optBoolean("arm")) yield null;
                                    try { yield Wake.reconcile(ClockActivity.this); }
                                    catch (Exception error) { yield new JSONObject().put("permission", "failed"); }
                                }
                                case "alarms" -> Wake.reconcile(ClockActivity.this);
                                case "authorize" -> { ask(); yield Wake.reconcile(ClockActivity.this); }
                                case "clock" -> Countdown.clock(ClockActivity.this);
                                default -> throw new ClockServer.Failure("invalid");
                            };
                            reply(id, result);
                        } catch (Exception error) { failure(id, error); }
                    });
                }
            } catch (Exception ignored) { }
        }
    }

    private void ask() {
        Uri packageUri = Uri.parse("package:" + getPackageName());
        if (!getSystemService(AlarmManager.class).canScheduleExactAlarms()) {
            startActivity(new Intent(Settings.ACTION_REQUEST_SCHEDULE_EXACT_ALARM, packageUri));
        } else if (Build.VERSION.SDK_INT >= 33 && checkSelfPermission(Manifest.permission.POST_NOTIFICATIONS) != PackageManager.PERMISSION_GRANTED) {
            requestPermissions(new String[]{ Manifest.permission.POST_NOTIFICATIONS }, 8);
        } else if (Build.VERSION.SDK_INT >= 34 && !getSystemService(NotificationManager.class).canUseFullScreenIntent()) {
            startActivity(new Intent(Settings.ACTION_MANAGE_APP_USE_FULL_SCREEN_INTENT, packageUri));
        }
    }

    private void reply(int id, Object result) throws Exception {
        send(id, new JSONObject().put("ok", true).put("result", result == null ? JSONObject.NULL : result));
    }

    private void failure(int id, Exception error) {
        try {
            ClockServer.Failure detail = error instanceof ClockServer.Failure value ? value : new ClockServer.Failure("storage");
            send(id, new JSONObject().put("ok", false).put("status", detail.status).put("code", detail.code));
        } catch (Exception ignored) { }
    }

    private void send(int id, JSONObject result) {
        runOnUiThread(() -> {
            if (web != null && ENTRY.equals(web.getUrl())) {
                String encoded = JSONObject.quote(result.toString()).replace("\u2028", "\\u2028").replace("\u2029", "\\u2029");
                web.evaluateJavascript("window.clockReply(" + id + ",JSON.parse(" + encoded + "))", null);
            }
        });
    }
}
