package org.webclock.mobile;

import android.content.Context;
import android.security.keystore.KeyGenParameterSpec;
import android.security.keystore.KeyProperties;
import android.util.AtomicFile;
import android.util.Base64;
import java.io.File;
import java.io.FileNotFoundException;
import java.io.FileOutputStream;
import java.nio.charset.StandardCharsets;
import java.security.KeyStore;
import java.util.Arrays;
import javax.crypto.Cipher;
import javax.crypto.KeyGenerator;
import javax.crypto.SecretKey;
import javax.crypto.spec.GCMParameterSpec;
import org.json.JSONArray;
import org.json.JSONObject;

// Only the advertisement name and pending flag cross the web bridge.
final class DeskAlarmKeys {
    private static final String ALIAS = "webclock-desk-alarms-v1";
    private final AtomicFile file;

    record Entry(String name, byte[] key, boolean pending) {}

    DeskAlarmKeys(Context context) {
        file = new AtomicFile(new File(context.getNoBackupFilesDir(), ALIAS));
    }

    byte[] stage() throws Exception {
        JSONObject entries = read();
        byte[] key = new byte[32];
        String name;
        do {
            DeskAlarmProtocol.RANDOM.nextBytes(key);
            name = DeskAlarmProtocol.name(key);
        } while (entries.has(name));
        entries.put(name, new JSONObject().put("key", Base64.encodeToString(key, Base64.NO_WRAP))
            .put("pending", true));
        save(entries);
        return key;
    }

    JSONArray list() throws Exception {
        JSONObject entries = read();
        JSONArray result = new JSONArray();
        for (var names = entries.keys(); names.hasNext();) {
            String name = names.next();
            result.put(new JSONObject().put("name", name).put("pending", entries.getJSONObject(name).getBoolean("pending")));
        }
        return result;
    }

    Entry get(String name) throws Exception {
        JSONObject data = read().optJSONObject(name);
        if (data == null) throw new ClockServer.Failure("desk_alarm_key");
        byte[] key = Base64.decode(data.getString("key"), Base64.NO_WRAP);
        if (key.length != 32 || !name.equals(DeskAlarmProtocol.name(key))) throw new ClockServer.Failure("storage");
        return new Entry(name, key, data.getBoolean("pending"));
    }

    void confirm(String name) throws Exception {
        JSONObject entries = read();
        entries.getJSONObject(name).put("pending", false);
        save(entries);
    }

    void remove(String name) throws Exception {
        JSONObject entries = read();
        if (entries.remove(name) != null) save(entries);
    }

    private SecretKey key(boolean create) throws Exception {
        KeyStore store = KeyStore.getInstance("AndroidKeyStore");
        store.load(null);
        if (store.containsAlias(ALIAS)) return (SecretKey) store.getKey(ALIAS, null);
        if (!create) throw new ClockServer.Failure("storage");
        KeyGenerator generator = KeyGenerator.getInstance(KeyProperties.KEY_ALGORITHM_AES, "AndroidKeyStore");
        generator.init(new KeyGenParameterSpec.Builder(ALIAS, KeyProperties.PURPOSE_ENCRYPT | KeyProperties.PURPOSE_DECRYPT)
            .setKeySize(256).setBlockModes(KeyProperties.BLOCK_MODE_GCM)
            .setEncryptionPaddings(KeyProperties.ENCRYPTION_PADDING_NONE).build());
        return generator.generateKey();
    }

    private JSONObject read() throws Exception {
        byte[] data;
        try { data = file.readFully(); }
        catch (FileNotFoundException missing) {
            if (file.getBaseFile().exists()) throw missing;
            return new JSONObject();
        }
        Cipher cipher = Cipher.getInstance("AES/GCM/NoPadding");
        cipher.init(Cipher.DECRYPT_MODE, key(false), new GCMParameterSpec(128, data, 0, 12));
        byte[] encoded = cipher.doFinal(data, 12, data.length - 12);
        try { return new JSONObject(new String(encoded, StandardCharsets.UTF_8)); }
        finally { Arrays.fill(encoded, (byte) 0); }
    }

    private void save(JSONObject entries) throws Exception {
        Cipher cipher = Cipher.getInstance("AES/GCM/NoPadding");
        cipher.init(Cipher.ENCRYPT_MODE, key(true));
        byte[] encoded = entries.toString().getBytes(StandardCharsets.UTF_8);
        byte[] encrypted;
        try { encrypted = cipher.doFinal(encoded); }
        finally { Arrays.fill(encoded, (byte) 0); }
        FileOutputStream out = file.startWrite();
        try {
            out.write(cipher.getIV());
            out.write(encrypted);
            file.finishWrite(out);
        } catch (Exception failure) {
            file.failWrite(out);
            throw failure;
        }
        // AtomicFile reports some write failures through logging, so confirm the stored value.
        if (!entries.toString().equals(read().toString())) throw new ClockServer.Failure("storage");
    }
}
