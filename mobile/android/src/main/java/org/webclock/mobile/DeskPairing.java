package org.webclock.mobile;

import android.Manifest;
import android.app.Activity;
import android.app.Application;
import android.app.KeyguardManager;
import android.content.BroadcastReceiver;
import android.content.Context;
import android.content.Intent;
import android.content.IntentFilter;
import android.content.pm.PackageManager;
import android.net.ConnectivityManager;
import android.net.InetAddresses;
import android.net.LinkProperties;
import android.net.Network;
import android.net.NetworkCapabilities;
import android.net.NetworkRequest;
import android.net.RouteInfo;
import android.net.wifi.WifiManager;
import android.net.wifi.WifiNetworkSpecifier;
import android.os.Build;
import android.os.Bundle;
import android.os.Handler;
import android.os.Looper;
import android.os.PowerManager;
import android.os.SystemClock;
import android.util.JsonReader;
import android.util.JsonToken;
import com.google.zxing.client.android.Intents;
import com.journeyapps.barcodescanner.ScanOptions;
import org.json.JSONObject;

import java.io.InputStream;
import java.io.StringReader;
import java.net.HttpURLConnection;
import java.net.Proxy;
import java.net.URI;
import java.net.URL;
import java.nio.charset.StandardCharsets;
import java.security.SecureRandom;
import java.util.ArrayList;
import java.util.List;
import java.util.concurrent.ExecutorService;
import java.util.concurrent.Future;
import java.util.function.Consumer;

final class DeskPairing {
    private static final String CANCELLED = "desk_scan_cancelled";
    private static final String UNAVAILABLE = "desk_scan_unavailable";
    private static final String HOTSPOT = "desk_hotspot_failed";
    private static final String PORTAL = "desk_portal_failed";
    private static final String EXPIRED = "desk_invite_expired";
    private static final long INVITE_MS = 600_000;
    private static final int SCAN_MS = 90_000;
    private static final int JOIN_MS = 45_000;
    private static final int POST_MS = 10_000;
    private static final int IO_MS = 4_000;
    private static final List<String> HOSTS = List.of("192.168.4.1", "172.31.255.1");
    private static final String WIFI_PERMISSION = Build.VERSION.SDK_INT >= 33
        ? Manifest.permission.NEARBY_WIFI_DEVICES : Manifest.permission.ACCESS_FINE_LOCATION;

    private enum Stage { CHECKING, PERMISSION, SCANNING, JOINING, POSTING }

    private static final class Session {
        final int request;
        final String url;
        final JSONObject scope;
        final byte[] payload;
        final long expires;
        final long deadline;
        final Consumer<String> reply;
        Stage stage = Stage.CHECKING;
        Runnable timeout;
        Runnable pendingForegroundAction;
        ConnectivityManager.NetworkCallback callback;
        Future<?> work;
        volatile boolean finished;
        volatile HttpURLConnection connection;

        Session(int request, String url, JSONObject scope, byte[] payload, long expires, long remaining,
                Consumer<String> reply) {
            this.request = request;
            this.url = url;
            this.scope = scope;
            this.payload = payload;
            this.expires = expires;
            deadline = SystemClock.elapsedRealtime() + Math.min(remaining, INVITE_MS);
            this.reply = reply;
        }

        long remaining() {
            return Math.min(expires - System.currentTimeMillis(), deadline - SystemClock.elapsedRealtime());
        }
    }

    private final Activity activity;
    private final ClockServer server;
    private final ExecutorService executor;
    private final ConnectivityManager connectivity;
    private final PowerManager power;
    private final KeyguardManager keyguard;
    private final Handler main = new Handler(Looper.getMainLooper());
    private Session active;
    private int nextRequest = 100;
    private int startedActivities;
    private boolean resumed;
    private volatile boolean focusedAndResumed;

    private final Application.ActivityLifecycleCallbacks visibility = new Application.ActivityLifecycleCallbacks() {
        private boolean pairingActivity(Activity candidate) {
            return candidate == activity || candidate instanceof DeskQrActivity;
        }

        @Override public void onActivityStarted(Activity candidate) {
            if (pairingActivity(candidate)) startedActivities++;
        }

        @Override public void onActivityStopped(Activity candidate) {
            if (!pairingActivity(candidate)) return;
            startedActivities--;
            // The in-app scanner starts before the clock stops. Translucent system prompts only pause it.
            if (startedActivities == 0 && !candidate.isChangingConfigurations()) cancel();
        }

        @Override public void onActivityCreated(Activity candidate, Bundle state) { }
        @Override public void onActivityResumed(Activity candidate) { }
        @Override public void onActivityPaused(Activity candidate) { }
        @Override public void onActivitySaveInstanceState(Activity candidate, Bundle state) { }
        @Override public void onActivityDestroyed(Activity candidate) { }
    };

    private final BroadcastReceiver screenOff = new BroadcastReceiver() {
        @Override public void onReceive(Context context, Intent intent) {
            if (Intent.ACTION_SCREEN_OFF.equals(intent.getAction())) cancel();
        }
    };

    DeskPairing(Activity activity, ClockServer server, ExecutorService executor) {
        this.activity = activity;
        this.server = server;
        this.executor = executor;
        connectivity = activity.getSystemService(ConnectivityManager.class);
        power = activity.getSystemService(PowerManager.class);
        keyguard = activity.getSystemService(KeyguardManager.class);
        activity.getApplication().registerActivityLifecycleCallbacks(visibility);
    }

    void setResumed(boolean value) {
        resumed = value;
        windowFocusChanged(activity.hasWindowFocus());
    }

    void windowFocusChanged(boolean focused) {
        focusedAndResumed = resumed && focused;
        Session session = active;
        if (session == null) return;
        // Consent can cover the clock during JOINING. HTTP starts only after it returns to the foreground.
        if (session.stage == Stage.POSTING && !focusedAndResumed) cancel();
        else continueInForeground(session);
    }

    private boolean canInteract() {
        return focusedAndResumed && power.isInteractive() && !keyguard.isKeyguardLocked();
    }

    private void inForeground(Session session, Runnable action) {
        session.pendingForegroundAction = action;
        continueInForeground(session);
    }

    private void continueInForeground(Session session) {
        Runnable action = session.pendingForegroundAction;
        if (action == null || !current(session) || !canInteract()) return;
        session.pendingForegroundAction = null;
        action.run();
    }

    void start(JSONObject args, Consumer<String> reply) {
        if (active != null || activity.isFinishing()) {
            reply.accept(UNAVAILABLE);
            return;
        }
        if (!canInteract()) {
            reply.accept(CANCELLED);
            return;
        }
        Object expiry = args.opt("expires");
        if (!(expiry instanceof Integer || expiry instanceof Long) ||
            !(args.opt("value") instanceof String value) || value.isEmpty() || value.length() > 600) {
            reply.accept(UNAVAILABLE);
            return;
        }
        long expires = ((Number) expiry).longValue();
        long now = System.currentTimeMillis();
        if (expires <= now || expires > now + INVITE_MS + 30_000) {
            reply.accept(expires <= now ? EXPIRED : UNAVAILABLE);
            return;
        }
        Session session;
        try {
            JSONObject fields = new JSONObject();
            try (JsonReader reader = new JsonReader(new StringReader(value))) {
                reader.beginObject();
                while (reader.hasNext()) {
                    String field = reader.nextName();
                    if (fields.has(field) || reader.peek() != JsonToken.STRING) throw new IllegalArgumentException();
                    fields.put(field, reader.nextString());
                }
                reader.endObject();
                if (reader.peek() != JsonToken.END_DOCUMENT || fields.length() != 3) throw new IllegalArgumentException();
            }
            String url = fields.getString("url"), group = fields.getString("group"), code = fields.getString("code");
            URI uri = URI.create(url);
            if (url.length() > 320 || !url.equals(ClockServer.baseURL(url)) || uri.getRawAuthority().length() > 96 ||
                uri.getPort() == 0 || !group.matches("[0-9a-f]{32}") || !code.matches("[A-HJKM-NP-Z2-9]{6}")) {
                throw new IllegalArgumentException();
            }
            // The desk expects compact JSON. The validated fields contain no JSON escape characters.
            byte[] payload = ("{\"url\":\"" + url + "\",\"group\":\"" + group + "\",\"code\":\"" + code + "\"}")
                .getBytes(StandardCharsets.UTF_8);
            session = new Session(nextRequest++, url, args.optJSONObject("scope"), payload, expires, expires - now, reply);
            activity.registerReceiver(screenOff, new IntentFilter(Intent.ACTION_SCREEN_OFF));
        } catch (Exception invalid) {
            reply.accept(UNAVAILABLE);
            return;
        }
        active = session;
        arm(session, SCAN_MS, UNAVAILABLE);
        session.work = executor.submit(() -> {
            boolean allowed = scopeMatches(session);
            main.post(() -> {
                if (!current(session)) return;
                if (allowed) inForeground(session, () -> requestPermissions(session));
                else finish(session, UNAVAILABLE);
            });
        });
    }

    private boolean scopeMatches(Session session) {
        try {
            return server.hasDeskPairingScope(session.url, session.scope);
        } catch (Exception unavailable) {
            return false;
        }
    }

    private boolean granted(String permission) {
        return activity.checkSelfPermission(permission) == PackageManager.PERMISSION_GRANTED;
    }

    private boolean wifiEnabled() {
        WifiManager wifi = activity.getApplicationContext().getSystemService(WifiManager.class);
        return connectivity != null && wifi != null && wifi.isWifiEnabled();
    }

    private void requestPermissions(Session session) {
        if (!activity.getPackageManager().hasSystemFeature(PackageManager.FEATURE_CAMERA_ANY)) {
            finish(session, UNAVAILABLE);
            return;
        }
        if (!wifiEnabled()) {
            finish(session, HOTSPOT);
            return;
        }
        List<String> missing = new ArrayList<>();
        if (!granted(Manifest.permission.CAMERA)) missing.add(Manifest.permission.CAMERA);
        if (!granted(WIFI_PERMISSION)) {
            if (Build.VERSION.SDK_INT < 33) missing.add(Manifest.permission.ACCESS_COARSE_LOCATION);
            missing.add(WIFI_PERMISSION);
        }
        if (missing.isEmpty()) openScanner(session);
        else {
            session.stage = Stage.PERMISSION;
            activity.requestPermissions(missing.toArray(new String[0]), session.request);
        }
    }

    boolean permissionResult(int request, boolean cancelled) {
        Session session = active;
        if (session == null || session.request != request || session.stage != Stage.PERMISSION) return false;
        if (current(session)) {
            if (cancelled) finish(session, CANCELLED);
            else if (!granted(Manifest.permission.CAMERA)) finish(session, UNAVAILABLE);
            else if (!granted(WIFI_PERMISSION)) finish(session, HOTSPOT);
            else inForeground(session, () -> openScanner(session));
        }
        return true;
    }

    private void openScanner(Session session) {
        try {
            ScanOptions options = new ScanOptions().setCaptureActivity(DeskQrActivity.class)
                .setDesiredBarcodeFormats(ScanOptions.QR_CODE).setOrientationLocked(false)
                .setBeepEnabled(false).setPrompt(activity.getString(R.string.desk_qr_prompt));
            activity.startActivityForResult(options.createScanIntent(activity), session.request);
            session.stage = Stage.SCANNING;
        } catch (RuntimeException unavailable) {
            finish(session, UNAVAILABLE);
        }
    }

    void scanResult(int request, int result, Intent data) {
        Session session = active;
        if (session == null || session.request != request || session.stage != Stage.SCANNING) return;
        session.stage = Stage.JOINING;
        if (!current(session)) return;
        if (result == Activity.RESULT_FIRST_USER) {
            finish(session, CANCELLED);
            return;
        }
        String password = result == Activity.RESULT_OK && data != null &&
            ScanOptions.QR_CODE.equals(data.getStringExtra(Intents.Scan.RESULT_FORMAT))
            ? DeskPairingProtocol.password(data.getStringExtra(Intents.Scan.RESULT)) : null;
        if (password == null) finish(session, UNAVAILABLE);
        else inForeground(session, () -> join(session, password));
    }

    private void join(Session session, String password) {
        try {
            if (!wifiEnabled() || !granted(WIFI_PERMISSION)) {
                finish(session, HOTSPOT);
                return;
            }
            var specifier = new WifiNetworkSpecifier.Builder().setSsid(DeskPairingProtocol.SSID)
                .setWpa2Passphrase(password).build();
            var request = new NetworkRequest.Builder().addTransportType(NetworkCapabilities.TRANSPORT_WIFI)
                .removeCapability(NetworkCapabilities.NET_CAPABILITY_INTERNET).setNetworkSpecifier(specifier).build();
            var callback = new ConnectivityManager.NetworkCallback() {
                @Override public void onLinkPropertiesChanged(Network network, LinkProperties properties) {
                    if (current(session) && session.stage == Stage.JOINING) {
                        String host = portalHost(properties);
                        inForeground(session, host == null ? null : () -> post(session, network, host, password));
                    }
                }

                @Override public void onUnavailable() {
                    session.callback = null;
                    finish(session, HOTSPOT);
                }

                @Override public void onLost(Network network) {
                    // The desk can close its hotspot just after sending the ACK.
                    if (session.stage == Stage.JOINING) finish(session, HOTSPOT);
                }
            };
            if (!canInteract()) {
                finish(session, CANCELLED);
                return;
            }
            arm(session, JOIN_MS, HOTSPOT);
            connectivity.requestNetwork(request, callback, main, JOIN_MS);
            session.callback = callback;
        } catch (RuntimeException unavailable) {
            finish(session, HOTSPOT);
        }
    }

    private static String portalHost(LinkProperties properties) {
        for (String host : HOSTS) {
            var address = InetAddresses.parseNumericAddress(host);
            for (RouteInfo route : properties.getRoutes()) {
                if (!route.isDefaultRoute() && !route.hasGateway() && route.matches(address)) return host;
            }
        }
        return null;
    }

    private void post(Session session, Network network, String host, String password) {
        session.stage = Stage.POSTING;
        arm(session, POST_MS, PORTAL);
        session.work = executor.submit(() -> {
            String result = scopeMatches(session) ? send(session, network, host, password) : UNAVAILABLE;
            main.post(() -> finish(session, result));
        });
    }

    private void requireForeground(Session session) throws ClockServer.Failure {
        if (session.remaining() <= 0) throw new ClockServer.Failure(EXPIRED);
        if (session.finished || !canInteract()) throw new ClockServer.Failure(CANCELLED);
    }

    private String send(Session session, Network network, String host, String password) {
        HttpURLConnection connection = null;
        try {
            requireForeground(session);
            byte[] nonce = new byte[12];
            new SecureRandom().nextBytes(nonce);
            var packet = DeskPairingProtocol.seal(session.payload, password, nonce);
            connection = (HttpURLConnection) network.openConnection(new URL("http://" + host + "/webclock-pair/native"), Proxy.NO_PROXY);
            session.connection = connection;
            connection.setInstanceFollowRedirects(false);
            connection.setConnectTimeout(IO_MS);
            connection.setReadTimeout(IO_MS);
            connection.setUseCaches(false);
            connection.setRequestMethod("POST");
            connection.setRequestProperty("Content-Type", "application/octet-stream");
            connection.setRequestProperty("Connection", "close");
            connection.setRequestProperty("Accept-Encoding", "identity");
            connection.setDoOutput(true);
            connection.setFixedLengthStreamingMode(packet.body().length);
            requireForeground(session);
            try (var out = connection.getOutputStream()) {
                requireForeground(session);
                out.write(packet.body());
            }
            if (connection.getResponseCode() != HttpURLConnection.HTTP_OK) return PORTAL;
            try (InputStream in = connection.getInputStream()) {
                byte[] response = new byte[64];
                for (int offset = 0; offset < response.length;) {
                    int count = in.read(response, offset, response.length - offset);
                    if (count < 0) return PORTAL;
                    offset += count;
                }
                if (in.read() != -1 || !packet.accepts(response)) return PORTAL;
                requireForeground(session);
                return null;
            }
        } catch (ClockServer.Failure failure) {
            return failure.code;
        } catch (Exception unavailable) {
            return PORTAL;
        } finally {
            if (connection != null) connection.disconnect();
            session.connection = null;
        }
    }

    private void arm(Session session, long timeout, String error) {
        if (session.timeout != null) main.removeCallbacks(session.timeout);
        session.timeout = () -> finish(session, error);
        main.postDelayed(session.timeout, Math.min(timeout, Math.max(0, session.remaining())));
    }

    private boolean current(Session session) {
        if (active != session) return false;
        if (session.remaining() > 0) return true;
        finish(session, EXPIRED);
        return false;
    }

    boolean cancel() {
        if (active == null) return false;
        finish(active, CANCELLED);
        return true;
    }

    void close() {
        cancel();
        activity.getApplication().unregisterActivityLifecycleCallbacks(visibility);
    }

    private void finish(Session session, String error) {
        if (active != session) return;
        active = null;
        session.finished = true;
        session.pendingForegroundAction = null;
        activity.unregisterReceiver(screenOff);
        main.removeCallbacks(session.timeout);
        if (session.stage == Stage.SCANNING) activity.finishActivity(session.request);
        if (session.callback != null) connectivity.unregisterNetworkCallback(session.callback);
        if (session.work != null) session.work.cancel(true);
        HttpURLConnection connection = session.connection;
        if (connection != null) connection.disconnect();
        if (session.remaining() <= 0) session.reply.accept(EXPIRED);
        else if (error != null && session.stage == Stage.POSTING) session.reply.accept(PORTAL);
        else session.reply.accept(error);
    }
}
