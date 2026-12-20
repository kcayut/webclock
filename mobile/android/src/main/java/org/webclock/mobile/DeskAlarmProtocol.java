package org.webclock.mobile;

import java.io.ByteArrayOutputStream;
import java.nio.charset.StandardCharsets;
import java.security.GeneralSecurityException;
import java.security.MessageDigest;
import java.security.SecureRandom;
import java.util.Arrays;
import java.util.Locale;
import javax.crypto.Cipher;
import javax.crypto.spec.GCMParameterSpec;
import javax.crypto.spec.SecretKeySpec;

final class DeskAlarmProtocol {
    static final int CHUNK = 20;
    static final int MAX_REPLY = 6144 + 28;
    static final SecureRandom RANDOM = new SecureRandom();
    private static final byte[] PROVISION = {1, 0, 0, (byte) 255, (byte) 254, 0, 0, 0, 0};

    static byte[] provision(byte[] key) {
        if (key.length != 32) throw new IllegalArgumentException();
        byte[] payload = Arrays.copyOf(PROVISION, 41);
        System.arraycopy(key, 0, payload, 9, 32);
        return payload;
    }

    static String name(byte[] key) throws GeneralSecurityException {
        byte[] digest = MessageDigest.getInstance("SHA-256").digest(key);
        return String.format(Locale.ROOT, "WA%02X%02X%02X", digest[0], digest[1], digest[2]);
    }

    static byte[] frame(byte[] key, byte[] challenge, byte[] nonce, byte[] request) throws GeneralSecurityException {
        if (challenge.length != 16 || nonce.length != 12 || request.length == 0 || request.length > 512)
            throw new GeneralSecurityException();
        Cipher cipher = cipher(Cipher.ENCRYPT_MODE, key, nonce, "WC-A1-Q", challenge);
        byte[] body = cipher.doFinal(request);
        int length = nonce.length + body.length;
        ByteArrayOutputStream frame = new ByteArrayOutputStream(length + 2);
        frame.write(length >> 8);
        frame.write(length & 255);
        frame.write(nonce, 0, nonce.length);
        frame.write(body, 0, body.length);
        return frame.toByteArray();
    }

    static byte[] open(byte[] key, byte[] challenge, byte[] requestNonce, byte[] response)
            throws GeneralSecurityException {
        if (response.length <= 28 || response.length > MAX_REPLY) throw new GeneralSecurityException();
        Cipher cipher = cipher(Cipher.DECRYPT_MODE, key, Arrays.copyOfRange(response, 0, 12), "WC-A1-R", challenge);
        cipher.updateAAD(requestNonce);
        return cipher.doFinal(response, 12, response.length - 12);
    }

    private static Cipher cipher(int mode, byte[] key, byte[] nonce, String label, byte[] challenge)
            throws GeneralSecurityException {
        Cipher cipher = Cipher.getInstance("AES/GCM/NoPadding");
        cipher.init(mode, new SecretKeySpec(key, "AES"), new GCMParameterSpec(128, nonce));
        cipher.updateAAD(label.getBytes(StandardCharsets.US_ASCII));
        cipher.updateAAD(challenge);
        return cipher;
    }
}
