package org.webclock.mobile;

import android.content.Context;
import android.security.keystore.KeyGenParameterSpec;
import android.security.keystore.KeyProperties;
import android.util.Base64;
import org.json.JSONObject;

import java.io.ByteArrayInputStream;
import java.io.ByteArrayOutputStream;
import java.io.IOException;
import java.io.InputStream;
import java.net.CookieManager;
import java.net.URI;
import java.net.Proxy;
import java.nio.charset.StandardCharsets;
import java.security.KeyStore;
import java.util.Arrays;
import java.util.List;
import java.util.Map;
import java.util.regex.Pattern;
import javax.crypto.Cipher;
import javax.crypto.KeyGenerator;
import javax.crypto.SecretKey;
import javax.crypto.spec.GCMParameterSpec;
import java.security.cert.CertificateFactory;
import java.security.cert.X509Certificate;
import javax.net.ssl.HttpsURLConnection;
import javax.net.ssl.SSLContext;
import javax.net.ssl.TrustManagerFactory;

final class ClockServer {
    static final class Failure extends Exception {
        final String code;
        final int status;
        Failure(String code) { this(code, 0); }
        Failure(String code, int status) {
            super(code);
            this.code = code;
            this.status = status;
        }
    }

    private static final String MOBILE = "/api/v1/mobile";
    private static final String KEY = "webclock-server-v1";
    private static final Pattern ROUTE = Pattern.compile(
        "^(?:/targets|/reminders|/groups/[A-Za-z0-9_-]{1,128}/invite|/devices/[A-Za-z0-9_-]{1,128}/reminders|/(alarms|devices|groups)(/[A-Za-z0-9_-]{1,128})?(/(alarm-sync|authorization|sync|deliveries))?"
        + "(\\?device_id=[A-Za-z0-9_-]{1,128}(&device_id=[A-Za-z0-9_-]{1,128}){0,9})?)$");
    private final Context context;
    private volatile String restrictedClient;

    ClockServer(Context context) { this.context = context; }

    private SecretKey key(boolean create) throws Exception {
        KeyStore store = KeyStore.getInstance("AndroidKeyStore");
        store.load(null);
        if (store.containsAlias(KEY)) return (SecretKey) store.getKey(KEY, null);
        if (!create) throw new Failure("storage");
        KeyGenerator maker = KeyGenerator.getInstance(KeyProperties.KEY_ALGORITHM_AES, "AndroidKeyStore");
        maker.init(new KeyGenParameterSpec.Builder(KEY, KeyProperties.PURPOSE_ENCRYPT | KeyProperties.PURPOSE_DECRYPT)
            .setBlockModes(KeyProperties.BLOCK_MODE_GCM).setEncryptionPaddings(KeyProperties.ENCRYPTION_PADDING_NONE).build());
        return maker.generateKey();
    }

    private JSONObject credentials() throws Exception {
        String encrypted = context.getSharedPreferences(KEY, Context.MODE_PRIVATE).getString("link", null);
        if (encrypted == null) return null;
        byte[] bytes = Base64.decode(encrypted, Base64.NO_WRAP);
        Cipher cipher = Cipher.getInstance("AES/GCM/NoPadding");
        cipher.init(Cipher.DECRYPT_MODE, key(false), new GCMParameterSpec(128, Arrays.copyOfRange(bytes, 0, 12)));
        return new JSONObject(new String(cipher.doFinal(bytes, 12, bytes.length - 12), StandardCharsets.UTF_8));
    }

    private void store(JSONObject profile, String token) throws Exception {
        JSONObject secret = new JSONObject(profile.toString()).put("token", token);
        Cipher cipher = Cipher.getInstance("AES/GCM/NoPadding");
        cipher.init(Cipher.ENCRYPT_MODE, key(true));
        byte[] encrypted = cipher.doFinal(secret.toString().getBytes(StandardCharsets.UTF_8));
        ByteArrayOutputStream out = new ByteArrayOutputStream();
        out.write(cipher.getIV());
        out.write(encrypted);
        if (!context.getSharedPreferences(KEY, Context.MODE_PRIVATE).edit()
            .putString("link", Base64.encodeToString(out.toByteArray(), Base64.NO_WRAP)).commit()) throw new Failure("storage");
    }

    static String baseURL(String raw) throws Failure {
        try {
            URI url = new URI(raw.trim());
            if (!"https".equalsIgnoreCase(url.getScheme()) || url.getHost() == null || url.getUserInfo() != null ||
                url.getQuery() != null || url.getFragment() != null || url.getPort() > 65535) throw new IllegalArgumentException();
            for (String part : url.getRawPath().split("/")) {
                if (!part.matches("[A-Za-z0-9_.-]*") || part.equals(".") || part.equals("..")) throw new IllegalArgumentException();
            }
            return new URI("https", null, url.getHost().toLowerCase(java.util.Locale.ROOT),
                url.getPort() == 443 ? -1 : url.getPort(), url.getPath().replaceAll("/+$", ""), null, null).toString();
        } catch (Exception invalid) {
            throw new Failure("transport");
        }
    }

    private static boolean matchesScope(JSONObject saved, JSONObject scope) throws Exception {
        return saved != null && scope != null && saved.getString("url").equals(scope.optString("url")) &&
            saved.getString("owner").equals(scope.optString("owner")) &&
            saved.getString("client").equals(scope.optString("client"));
    }

    private static String retentionState(JSONObject journal) {
        JSONObject retention = journal.optJSONObject("retention");
        return retention == null ? "" : retention.optString("state");
    }

    private boolean serverRestricted(JSONObject journal, JSONObject scope) {
        return scope.optString("client").equals(restrictedClient) ||
            List.of("paused", "revoked").contains(retentionState(journal)) || journal.optBoolean("retentionChallenge");
    }

    private boolean privateAllowed(JSONObject journal, JSONObject scope) throws Exception {
        if (journal == null || !matchesScope(journal.optJSONObject("profile"), scope) ||
            journal.getJSONObject("profile").optBoolean("paused") || journal.optBoolean("retentionBlocked") ||
            serverRestricted(journal, scope)) return false;
        return !"active".equals(retentionState(journal)) ||
            journal.optJSONObject("retention").getString("revision").equals(journal.optString("retentionAck"));
    }

    boolean hasDeskPairingScope(String url, JSONObject scope) throws Exception {
        if (scope == null || !url.equals(scope.opt("url")) || scope.optBoolean("paused") ||
            !(scope.opt("owner") instanceof String owner) || owner.isEmpty() || owner.length() > 128 ||
            !(scope.opt("client") instanceof String client) || client.isEmpty() || client.length() > 128) return false;
        return privateAllowed(Journal.load(context), scope) && matchesScope(credentials(), scope);
    }

    static JSONObject localProfile(String raw) throws Exception {
        String prefix = "WEBCLOCK-SERVER:";
        if (raw == null || raw.length() > 1280 || !raw.startsWith(prefix)) throw new Failure("invalid");
        JSONObject profile = new JSONObject(raw.substring(prefix.length()));
        String url = profile.getString("url");
        if (!baseURL(url).equals(url)) throw new Failure("invalid");
        if (profile.length() == 1) return profile;
        if (profile.length() != 2) throw new Failure("invalid");
        URI address = URI.create(url);
        if (!address.getRawPath().isEmpty() || address.getPort() == 0 || !localHost(address.getHost()))
            throw new Failure("invalid");
        localTrust(profile.getString("ca"));
        return profile;
    }

    private static boolean localHost(String host) {
        if (host.endsWith(".local")) return true;
        if (!host.matches("[0-9]{1,3}(\\.[0-9]{1,3}){3}")) return false;
        String[] label = host.split("\\.");
        int first = Integer.parseInt(label[0]), second = Integer.parseInt(label[1]);
        return first == 10 || (first == 172 && second >= 16 && second <= 31) || (first == 192 && second == 168);
    }

    private static SSLContext localTrust(String ca) throws Exception {
        if (!ca.matches("[A-Za-z0-9+/]{128,640}={0,2}") || ca.length() > 640) throw new Failure("invalid");
        byte[] bytes = java.util.Base64.getDecoder().decode(ca);
        if (!java.util.Base64.getEncoder().encodeToString(bytes).equals(ca)) throw new Failure("invalid");
        X509Certificate certificate = (X509Certificate) CertificateFactory.getInstance("X.509")
            .generateCertificate(new ByteArrayInputStream(bytes));
        if (certificate.getBasicConstraints() != 0 || !Arrays.equals(bytes, certificate.getEncoded()))
            throw new Failure("invalid");
        certificate.checkValidity();
        KeyStore anchors = KeyStore.getInstance(KeyStore.getDefaultType());
        anchors.load(null);
        anchors.setCertificateEntry("webclock", certificate);
        TrustManagerFactory manager = TrustManagerFactory.getInstance(TrustManagerFactory.getDefaultAlgorithm());
        manager.init(anchors);
        SSLContext tls = SSLContext.getInstance("TLS");
        tls.init(null, manager.getTrustManagers(), null);
        return tls;
    }

    String deskPairingCA(String url, JSONObject scope) throws Exception {
        JSONObject saved = credentials();
        if (!matchesScope(saved, scope) || !url.equals(saved.optString("url"))) throw new Failure("scope");
        return saved.optString("ca");
    }

    JSONObject link(JSONObject args) throws Exception {
        String base = baseURL(args.getString("url"));
        JSONObject expected = args.optJSONObject("expected");
        if (expected != null && !base.equals(expected.optString("url"))) throw new Failure("scope");
        JSONObject saved = credentials();
        JSONObject journal = Journal.load(context);
        if (expected != null && journal != null && serverRestricted(journal, expected)) throw new Failure("sync_unavailable");
        String ca = "";
        if (saved != null && base.equals(saved.getString("url"))) ca = saved.optString("ca");
        String qr = args.optString("localProfile");
        if (!qr.isEmpty()) {
            JSONObject local = localProfile(qr);
            if (!base.equals(local.getString("url")) || (saved != null && !ca.equals(local.optString("ca"))))
                throw new Failure("scope");
            ca = local.optString("ca");
        }
        String user = args.optString("username").trim();
        String pass = args.optString("password");
        if (user.isEmpty() != pass.isEmpty() || user.length() > 255 || pass.length() > 1024) throw new Failure("invalid_login");
        if (user.isEmpty() && saved != null && base.equals(saved.getString("url"))) {
            try {
                JSONObject client = send("GET", base + MOBILE + "/me", saved.getString("token"), null, null, null, null, ca)
                    .getJSONObject("client");
                if (!saved.getString("owner").equals(client.getString("owner_id")) ||
                    (expected != null && !saved.getString("owner").equals(expected.optString("owner")))) throw new Failure("scope");
                saved.remove("token");
                saved.remove("ca");
                return saved.put("paused", false);
            } catch (Failure invalid) { if (invalid.status != 401) throw invalid; }
        }
        CookieManager cookies = new CookieManager();
        String csrf = send("GET", base + "/api/csrf", null, null, null, null, cookies, ca).getString("csrf_token");
        if (!user.isEmpty()) {
            csrf = send("POST", base + "/login", null, new JSONObject().put("username", user).put("password", pass),
                null, csrf, cookies, ca).getString("csrf_token");
        }
        JSONObject client = send("POST", base + MOBILE + "/auth/token", null,
            new JSONObject().put("name", "WebClock Android"), null, csrf, cookies, ca).getJSONObject("client");
        String owner = client.getString("owner_id");
        String token = client.getString("token");
        if (expected != null && !owner.equals(expected.optString("owner"))) {
            try { send("POST", base + MOBILE + "/auth/revoke", token, new JSONObject(), null, null, null, ca); }
            catch (Exception ignored) { }
            throw new Failure("scope");
        }
        JSONObject profile = new JSONObject().put("url", base).put("owner", owner)
            .put("client", client.getString("id")).put("paused", false).put("local_https", !ca.isEmpty());
        store(new JSONObject(profile.toString()).put("ca", ca), token);
        return profile;
    }

    JSONObject request(JSONObject input) throws Exception {
        JSONObject saved = credentials();
        if (saved == null) throw new Failure("unauthorized");
        JSONObject scope = input.optJSONObject("scope");
        if (!matchesScope(saved, scope)) throw new Failure("unauthorized");
        String method = input.getString("method");
        String route = input.getString("route");
        JSONObject journal = Journal.load(context);
        if (journal == null || !matchesScope(journal.optJSONObject("profile"), scope)) throw new Failure("scope");
        boolean retention = route.equals("/retention");
        if (retention ? !List.of("GET", "POST").contains(method) :
            !List.of("GET", "POST", "PATCH", "DELETE").contains(method) || !ROUTE.matcher(route).matches()) {
            throw new Failure("invalid");
        }
        if (!retention && !privateAllowed(journal, scope)) throw new Failure("sync_unavailable");
        try {
            JSONObject result = send(method, saved.getString("url") + MOBILE + route, saved.getString("token"),
                input.optJSONObject("body"), input.optString("match"), null, null, saved.optString("ca"));
            if (retention && method.equals("GET")) {
                boolean active = "active".equals(result.optString("state")) && saved.getString("owner").equals(result.optString("owner_id")) &&
                    saved.getString("client").equals(result.optString("client_id"));
                restrictedClient = active ? null : saved.getString("client");
            }
            return result;
        } catch (Failure error) {
            if (error.status == 403 && List.of("sync_paused", "sync_revoked").contains(error.code)) {
                restrictedClient = saved.getString("client");
            }
            throw error;
        }
    }

    void unlink(JSONObject input) throws Exception {
        JSONObject saved = credentials();
        if (saved != null) {
            if (!matchesScope(saved, input.optJSONObject("scope"))) throw new Failure("scope");
            if (!input.optBoolean("localOnly")) {
                // A paused link may still retire its own token.
                try {
                    JSONObject result = send("POST", saved.getString("url") + MOBILE + "/auth/revoke",
                        saved.getString("token"), new JSONObject(), null, null, null, saved.optString("ca"));
                    if (!"revoked".equals(result.optString("status"))) throw new Failure("invalid");
                } catch (Failure error) { if (error.status != 401) throw error; }
                if (!matchesScope(credentials(), saved)) throw new Failure("scope");
            }
        }
        if (!context.getSharedPreferences(KEY, Context.MODE_PRIVATE).edit().remove("link").commit()) {
            throw new Failure("storage");
        }
        restrictedClient = null;
    }

    private JSONObject send(String method, String url, String token, JSONObject body, String match,
                            String csrf, CookieManager cookies, String ca) throws Exception {
        HttpsURLConnection connection = null;
        try {
            URI uri = URI.create(url);
            connection = (HttpsURLConnection) (ca.isEmpty() ? uri.toURL().openConnection() :
                uri.toURL().openConnection(Proxy.NO_PROXY));
            if (!ca.isEmpty()) connection.setSSLSocketFactory(localTrust(ca).getSocketFactory());
            connection.setInstanceFollowRedirects(false);
            connection.setConnectTimeout(12000);
            connection.setReadTimeout(12000);
            connection.setUseCaches(false);
            connection.setRequestMethod(method);
            connection.setRequestProperty("Accept", "application/json");
            if (token != null) connection.setRequestProperty("Authorization", "Bearer " + token);
            if (csrf != null) connection.setRequestProperty("X-CSRF-Token", csrf);
            if (match != null && match.matches("[A-Za-z0-9_-]{1,128}")) connection.setRequestProperty("If-Match", "\"" + match + "\"");
            if (cookies != null) {
                for (Map.Entry<String, List<String>> item : cookies.get(uri, Map.of()).entrySet()) {
                    connection.setRequestProperty(item.getKey(), String.join("; ", item.getValue()));
                }
            }
            if (body != null) {
                connection.setRequestProperty("Content-Type", "application/json");
                connection.setDoOutput(true);
                byte[] data = body.toString().getBytes(StandardCharsets.UTF_8);
                connection.setFixedLengthStreamingMode(data.length);
                try (var writer = connection.getOutputStream()) { writer.write(data); }
            }
            int status = connection.getResponseCode();
            if (cookies != null) cookies.put(uri, connection.getHeaderFields());
            boolean accepted = status >= 200 && status < 300;
            InputStream response = accepted ? connection.getInputStream() : connection.getErrorStream();
            JSONObject json = null;
            if (response != null) {
                try (response; ByteArrayOutputStream output = new ByteArrayOutputStream()) {
                    byte[] buffer = new byte[8192];
                    for (int read; (read = response.read(buffer)) != -1;) {
                        if (output.size() + read > 8_000_000) throw new Failure("invalid");
                        output.write(buffer, 0, read);
                    }
                    try { json = new JSONObject(output.toString(StandardCharsets.UTF_8.name())); }
                    catch (org.json.JSONException invalid) { if (accepted) throw new Failure("invalid"); }
                }
            }
            if (!accepted) throw new Failure(status == 401 ? "unauthorized" :
                json == null ? "server" : json.optString("code", "server"), status);
            if (json == null) throw new Failure("invalid");
            return json;
        } catch (IOException error) {
            throw new Failure("network");
        } finally {
            if (connection != null) connection.disconnect();
        }
    }
}
