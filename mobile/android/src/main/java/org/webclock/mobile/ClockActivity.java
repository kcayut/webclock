package org.webclock.mobile;

import android.Manifest;
import android.app.Activity;
import android.app.AlarmManager;
import android.app.NotificationManager;
import android.content.ActivityNotFoundException;
import android.content.ClipData;
import android.content.ClipboardManager;
import android.content.Intent;
import android.content.pm.PackageManager;
import android.graphics.Color;
import android.net.Uri;
import android.os.Build;
import android.os.Handler;
import android.os.Bundle;
import android.os.PersistableBundle;
import android.provider.Settings;
import android.view.WindowInsets;
import android.webkit.JavascriptInterface;
import android.webkit.WebResourceRequest;
import android.webkit.WebView;
import android.webkit.WebViewClient;
import android.widget.FrameLayout;
import org.json.JSONObject;
import com.google.zxing.client.android.Intents;
import com.journeyapps.barcodescanner.ScanOptions;

import java.nio.charset.StandardCharsets;
import java.util.List;
import java.util.concurrent.ExecutorService;
import java.util.concurrent.Executors;

public final class ClockActivity extends Activity {
    private static final String ENTRY = "file:///android_asset/index.html";
    private static final String SERVER_DOWNLOADS = "https://github.com/kcayut/webclock/releases/latest";
    private static final String SERVER_SOURCE = "https://github.com/kcayut/webclock/blob/main/doc/development/source-installation.md#source-install";
    private static final String DESK_SETUP = "http://192.168.4.1/webclock-pair";
    private static final String DESK_PAIRING_EXPIRY = "org.webclock.mobile.desk_pairing_expiry";
    private final ExecutorService executor = Executors.newSingleThreadExecutor();
    private static final int LOCAL_SERVER_QR = 58010;
    private static final int ALARM_PERMISSION = 58011;
    private static final String[] ALARM_PERMISSIONS = { Manifest.permission.BLUETOOTH_SCAN,
        Manifest.permission.BLUETOOTH_CONNECT };
    private DeskAlarmKeys alarmKeys;
    private DeskAlarmBluetooth alarmLink;
    private boolean resumed;
    private boolean requestingAlarmPermissions;
    private Runnable authorizedAlarm;
    private Integer pendingAlarmReply;
    private Integer serverScan;
    private WebView web;
    private ClockServer server;
    private DeskPairing deskPairing;

    @Override public void onCreate(Bundle saved) {
        super.onCreate(saved);
        server = new ClockServer(getApplicationContext());
        alarmKeys = new DeskAlarmKeys(this);
        deskPairing = new DeskPairing(this, server, executor, alarmKeys);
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
                        (SERVER_DOWNLOADS.equals(url.toString()) || SERVER_SOURCE.equals(url.toString()) ||
                                DESK_SETUP.equals(url.toString()))) {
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
        resumed = true;
        deskPairing.setResumed(true);
        resumeAlarm();
        if (web != null) web.evaluateJavascript("window.clockResume?.()", null);
    }

    @Override protected void onPause() {
        resumed = false;
        cancelAlarmLink();
        deskPairing.setResumed(false);
        super.onPause();
    }

    @Override public void onWindowFocusChanged(boolean hasFocus) {
        super.onWindowFocusChanged(hasFocus);
        deskPairing.windowFocusChanged(hasFocus);
        if (hasFocus) { clearExpiredPairingClipboard(); resumeAlarm(); }
        else cancelAlarmLink();
    }

    private void clearExpiredPairingClipboard() {
        var clipboard = getSystemService(ClipboardManager.class);
        var description = clipboard.getPrimaryClipDescription();
        var extras = description == null ? null : description.getExtras();
        long expires = extras == null ? 0 : extras.getLong(DESK_PAIRING_EXPIRY);
        if (expires > 0 && expires <= System.currentTimeMillis()) clipboard.clearPrimaryClip();
    }

    @Override public void onBackPressed() {
        if (alarmLink != null) { cancelAlarmLink(); return; }
        if (deskPairing.cancel()) return;
        web.evaluateJavascript("window.clockBack?.() ?? false", result -> {
            if (!"true".equals(result)) super.onBackPressed();
        });
    }

    @Override public void onRequestPermissionsResult(int request, String[] grants, int[] results) {
        super.onRequestPermissionsResult(request, grants, results);
        if (deskPairing.permissionResult(request, results.length == 0)) return;
        if (request == ALARM_PERMISSION) {
            requestingAlarmPermissions = false;
            if (pendingAlarmReply == null) return;
            if (!alarmPermissionsGranted()) {
                int id = pendingAlarmReply;
                pendingAlarmReply = null;
                authorizedAlarm = null;
                failure(id, new ClockServer.Failure("desk_alarm_bluetooth"));
            } else resumeAlarm();
            return;
        }
        if (web != null) web.evaluateJavascript("window.clockResume?.()", null);
    }

    @Override protected void onActivityResult(int request, int result, Intent data) {
        super.onActivityResult(request, result, data);
        if (request == LOCAL_SERVER_QR && serverScan != null) {
            int id = serverScan;
            serverScan = null;
            try {
                if (result == RESULT_FIRST_USER) throw new ClockServer.Failure("desk_scan_cancelled");
                if (result != RESULT_OK || data == null || !ScanOptions.QR_CODE.equals(data.getStringExtra(Intents.Scan.RESULT_FORMAT)))
                    throw new ClockServer.Failure("desk_scan_unavailable");
                String raw = data.getStringExtra(Intents.Scan.RESULT);
                var profile = ClockServer.localProfile(raw);
                reply(id, new JSONObject().put("url", profile.getString("url")).put("value", raw));
            } catch (Exception invalid) { failure(id, invalid); }
            return;
        }
        deskPairing.scanResult(request, result, data);
    }

    @Override protected void onDestroy() {
        cancelAlarmLink();
        deskPairing.close();
        executor.shutdown();
        web.removeJavascriptInterface("WC");
        web.destroy();
        web = null;
        super.onDestroy();
    }

    private boolean alarmBusy() { return pendingAlarmReply != null || alarmLink != null; }

    private boolean alarmPermissionsGranted() {
        for (String permission : ALARM_PERMISSIONS)
            if (checkSelfPermission(permission) != PackageManager.PERMISSION_GRANTED) return false;
        return true;
    }

    private void cancelAlarmLink() {
        if (alarmLink != null) alarmLink.cancel();
    }

    private void resumeAlarm() {
        if (!resumed || !hasWindowFocus() || authorizedAlarm == null || requestingAlarmPermissions) return;
        Runnable start = authorizedAlarm;
        authorizedAlarm = null;
        pendingAlarmReply = null;
        start.run();
    }

    private void requestAlarm(int id, JSONObject args) throws Exception {
        if (!resumed || !hasWindowFocus()) throw new ClockServer.Failure("desk_scan_cancelled");
        if (alarmBusy() || deskPairing.busy() || serverScan != null) throw new ClockServer.Failure("desk_scan_unavailable");
        JSONObject command = args.getJSONObject("command");
        String op = command.getString("op");
        byte[] request = command.toString().getBytes(StandardCharsets.UTF_8);
        if (request.length > 512 || !List.of("list", "set", "resolve", "unlink").contains(op))
            throw new ClockServer.Failure("desk_alarm_invalid");
        String name = args.getString("name");
        authorizedAlarm = () -> {
            try {
                DeskAlarmKeys.Entry entry = alarmKeys.get(name);
                if (entry.pending() && !"list".equals(op)) {
                    java.util.Arrays.fill(entry.key(), (byte) 0);
                    throw new ClockServer.Failure("desk_alarm_key");
                }
                alarmLink = new DeskAlarmBluetooth(this, new Handler(getMainLooper()), entry, request, (result, error) -> {
                    alarmLink = null;
                    try {
                        if (error != null) throw new ClockServer.Failure(error);
                        if ("ok".equals(result.optString("status"))) {
                            if ("list".equals(op) && entry.pending() &&
                                result.opt("linked") instanceof Boolean && result.getJSONArray("slots").length() == 8)
                                alarmKeys.confirm(name);
                            else if ("unlink".equals(op)) alarmKeys.remove(name);
                        }
                        reply(id, result);
                    } catch (Exception failed) { failure(id, failed); }
                });
                alarmLink.start();
            } catch (Exception failed) { failure(id, failed); }
        };
        pendingAlarmReply = id;
        if (alarmPermissionsGranted()) resumeAlarm();
        else {
            requestingAlarmPermissions = true;
            try { requestPermissions(ALARM_PERMISSIONS, ALARM_PERMISSION); }
            catch (RuntimeException unavailable) {
                requestingAlarmPermissions = false;
                authorizedAlarm = null;
                pendingAlarmReply = null;
                throw new ClockServer.Failure("desk_alarm_bluetooth");
            }
        }
    }

    private final class Bridge {
        @JavascriptInterface public void postMessage(String raw) {
            if (raw == null || raw.length() > 8_000_000) return;
            try {
                JSONObject args = new JSONObject(raw);
                int id = args.getInt("id");
                switch (args.getString("op")) {
                    case "scanLocalServer" -> runOnUiThread(() -> {
                        try {
                            if (serverScan != null || web == null || alarmBusy()) throw new ClockServer.Failure("desk_scan_unavailable");
                            deskPairing.cancel();
                            var options = new ScanOptions().setCaptureActivity(DeskQrActivity.class)
                                .setDesiredBarcodeFormats(ScanOptions.QR_CODE).setOrientationLocked(false).setBeepEnabled(false)
                                .setPrompt(MobileLanguage.localized(ClockActivity.this).getString(R.string.server_qr_prompt));
                            serverScan = id;
                            startActivityForResult(options.createScanIntent(ClockActivity.this), LOCAL_SERVER_QR);
                        } catch (Exception error) {
                            if (serverScan != null && serverScan == id) serverScan = null;
                            failure(id, error);
                        }
                    });
                    case "scanDeskPairing", "scanDeskSettings" -> runOnUiThread(() -> {
                        if (alarmBusy() || serverScan != null) {
                            failure(id, new ClockServer.Failure("desk_scan_unavailable"));
                            return;
                        }
                        if (web != null) deskPairing.start(args, code -> {
                            try {
                                if (code != null) throw new ClockServer.Failure(code);
                                reply(id, new JSONObject());
                            } catch (Exception error) { failure(id, error); }
                        });
                    });
                    case "deskAlarm" -> runOnUiThread(() -> {
                        try { requestAlarm(id, args); }
                        catch (Exception error) { failure(id, error); }
                    });
                    case "link", "api", "unlink" -> executor.execute(() -> {
                        try {
                            Object result = switch (args.getString("op")) {
                                case "link" -> server.link(args);
                                case "api" -> server.request(args);
                                default -> { server.unlink(args); yield null; }
                            };
                            reply(id, result);
                        }
                        catch (Exception error) { failure(id, error); }
                    });
                    default -> runOnUiThread(() -> {
                        try {
                            Object result = switch (args.getString("op")) {
                                case "load" -> Journal.load(ClockActivity.this);
                                case "deskAlarmKeys" -> alarmKeys.list();
                                case "deskAlarmForget" -> {
                                    if (alarmBusy() || deskPairing.busy()) throw new ClockServer.Failure("desk_scan_unavailable");
                                    alarmKeys.remove(args.getString("name"));
                                    yield null;
                                }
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
                                case "copyDeskPairing" -> {
                                    String value = args.getString("value");
                                    long now = System.currentTimeMillis();
                                    long expires = Math.min(args.getLong("expires"), now + 600_000L);
                                    if (value.isEmpty() || value.length() > 600 || expires <= now)
                                        throw new ClockServer.Failure("invalid");
                                    ClipData clip = ClipData.newPlainText("WebClock", value);
                                    PersistableBundle flags = new PersistableBundle();
                                    flags.putBoolean("android.content.extra.IS_SENSITIVE", true);
                                    flags.putLong(DESK_PAIRING_EXPIRY, expires);
                                    clip.getDescription().setExtras(flags);
                                    getSystemService(ClipboardManager.class).setPrimaryClip(clip);
                                    if (web != null) web.postDelayed(() -> {
                                        if (hasWindowFocus()) clearExpiredPairingClipboard();
                                    }, expires - now);
                                    yield null;
                                }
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
