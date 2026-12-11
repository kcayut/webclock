package org.webclock.mobile;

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
