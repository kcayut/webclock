package org.webclock.mobile;

import java.nio.ByteBuffer;
import java.nio.charset.StandardCharsets;
import java.security.GeneralSecurityException;
import java.security.MessageDigest;
import java.util.Arrays;
import java.util.regex.Pattern;
import javax.crypto.Cipher;
import javax.crypto.Mac;
import javax.crypto.spec.GCMParameterSpec;
import javax.crypto.spec.SecretKeySpec;

final class DeskPairingProtocol {
    static final String SSID = "WebClock-Pair";
    private static final Pattern QR = Pattern.compile("WIFI:T:WPA;S:" + SSID + ";P:([A-HJ-NP-Z2-9]{12});;");
    private static final byte[] HEX = "0123456789abcdef".getBytes(StandardCharsets.US_ASCII);

    static final int KEEP_ALARM = 0xffff;
    private static final Pattern BLE_QR = Pattern.compile("WEBCLOCK-BLE:1:(WC[A-HJ-NP-Z2-9]{6}):[A-HJ-NP-Z2-9]{32}");

    static String bleName(String qr) {
        if (qr == null) return null;
        var match = BLE_QR.matcher(qr);
        return match.matches() ? match.group(1) : null;
    }

    static byte[] blePayload(String ssid, String password, int alarm, long seconds, byte[] invite) {
        byte[] name = ssid.getBytes(StandardCharsets.UTF_8), psk = password.getBytes(StandardCharsets.UTF_8);
        if (name.length > 32 || ssid.indexOf(0) >= 0 || ssid.contains("\n") || ssid.contains("\r") ||
            (!password.isEmpty() && (ssid.isEmpty() || !password.matches("[ -~]{8,63}|[0-9a-fA-F]{64}"))) ||
            invite.length > 1280 || (alarm != KEEP_ALARM && (alarm < 0 || alarm >= 2880 ||
                name.length != 0 || invite.length != 0 || seconds != 0)) ||
            (alarm == KEEP_ALARM && (seconds < 1704067200L || seconds >= 4102444800L))) {
            throw new IllegalArgumentException();
        }
        return ByteBuffer.allocate(9 + name.length + psk.length + invite.length).put((byte) 1)
            .put((byte) name.length).put((byte) psk.length).putShort((short) alarm).putInt((int) seconds)
            .put(name).put(psk).put(invite).array();
    }

    static String password(String qr) {
        if (qr == null) return null;
        var match = QR.matcher(qr);
        return match.matches() ? match.group(1) : null;
    }

    static byte[] payload(String url, String group, String code, String ca) {
        if (!group.isEmpty() && !group.matches("[0-9a-f]{32}")) throw new IllegalArgumentException();
        // The desk expects compact JSON. The caller validates the remaining fields.
        String root = ca.isEmpty() ? "" : ",\"ca\":\"" + ca + "\"";
        return ("{\"url\":\"" + url + "\",\"group\":\"" + group + "\",\"code\":\"" + code + "\"" + root + "}")
            .getBytes(StandardCharsets.UTF_8);
    }

    record Packet(byte[] body, byte[] ack) {
        byte[] frame() {
            return ByteBuffer.allocate(body.length + 2).putShort((short) body.length).put(body).array();
        }

        boolean acceptsBle(byte[] value) {
            if (value == null || value.length != 16) return false;
            byte[] expected = new byte[16];
            for (int i = 0; i < expected.length; i++)
                expected[i] = (byte) ((Character.digit(ack[2 * i], 16) << 4) | Character.digit(ack[2 * i + 1], 16));
            return MessageDigest.isEqual(expected, value);
        }

        boolean accepts(byte[] response) {
            return MessageDigest.isEqual(ack, response);
        }
    }

    static Packet seal(byte[] payload, String password, byte[] nonce) throws GeneralSecurityException {
        byte[] key = MessageDigest.getInstance("SHA-256")
            .digest(("WebClock QR pairing v1\n" + password).getBytes(StandardCharsets.UTF_8));
        try {
            Cipher cipher = Cipher.getInstance("AES/GCM/NoPadding");
            cipher.init(Cipher.ENCRYPT_MODE, new SecretKeySpec(key, "AES"), new GCMParameterSpec(128, nonce));
            byte[] encrypted = cipher.doFinal(payload);
            byte[] body = Arrays.copyOf(nonce, nonce.length + encrypted.length);
            System.arraycopy(encrypted, 0, body, nonce.length, encrypted.length);

            Mac mac = Mac.getInstance("HmacSHA256");
            mac.init(new SecretKeySpec(key, "HmacSHA256"));
            mac.update("WebClock QR pairing ACK v1\n".getBytes(StandardCharsets.UTF_8));
            byte[] digest = mac.doFinal(nonce);
            byte[] ack = new byte[digest.length * 2];
            for (int index = 0; index < digest.length; index++) {
                ack[index * 2] = HEX[(digest[index] & 0xff) >>> 4];
                ack[index * 2 + 1] = HEX[digest[index] & 0x0f];
            }
            return new Packet(body, ack);
        } finally {
            Arrays.fill(key, (byte) 0);
        }
    }
}
