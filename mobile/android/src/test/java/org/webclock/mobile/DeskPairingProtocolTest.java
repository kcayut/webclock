package org.webclock.mobile;

import org.junit.Test;

import java.nio.charset.StandardCharsets;
import java.util.HexFormat;
import java.util.Locale;

import static org.junit.Assert.assertArrayEquals;
import static org.junit.Assert.assertEquals;
import static org.junit.Assert.assertFalse;
import static org.junit.Assert.assertNull;
import static org.junit.Assert.assertThrows;
import static org.junit.Assert.assertTrue;

public class DeskPairingProtocolTest {
    @Test public void matchesThePersistentAlarmRequestAndResponse() throws Exception {
        var hex = HexFormat.of();
        byte[] key = hex.parseHex("000102030405060708090a0b0c0d0e0f101112131415161718191a1b1c1d1e1f");
        byte[] challenge = hex.parseHex("202122232425262728292a2b2c2d2e2f");
        byte[] nonce = hex.parseHex("303132333435363738393a3b");
        byte[] request = "{\"op\":\"list\"}".getBytes(StandardCharsets.UTF_8);
        byte[] envelope = hex.parseHex("3c3d3e3f40414243444546470cfc4a84953ba0c48e984d434568016e8edbe2a936568b081f844b4175b337");
        assertEquals("WA630DCD", DeskAlarmProtocol.name(key));
        assertEquals("010000fffe00000000" + hex.formatHex(key), hex.formatHex(DeskAlarmProtocol.provision(key)));
        assertEquals("0029303132333435363738393a3bc8175eb0cb55686f4340face6f9b261ef07e88abbe5db95a0171e2741d",
            hex.formatHex(DeskAlarmProtocol.frame(key, challenge, nonce, request)));
        assertEquals("{\"status\":\"ok\"}", new String(DeskAlarmProtocol.open(key, challenge, nonce, envelope), StandardCharsets.UTF_8));
        nonce[0] ^= 1;
        assertThrows(java.security.GeneralSecurityException.class, () -> DeskAlarmProtocol.open(key, challenge, nonce, envelope));
    }

    @Test public void sealsBluetoothSettingsAndValidatesTheBinaryReceipt() throws Exception {
        String qr = "WEBCLOCK-BLE:1:WCAB2345:AAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAA";
        assertEquals("WCAB2345", DeskPairingProtocol.bleName(qr));
        assertNull(DeskPairingProtocol.bleName(qr + "\n"));
        assertNull(DeskPairingProtocol.bleName(qr.replace('A', 'I')));
        var invite = DeskPairingProtocol.payload("https://clock.example", "", "AB2345", "");
        var data = DeskPairingProtocol.blePayload("Cafe", "abcdefgh", 0xffff, 1800000000, invite);
        var hex = HexFormat.of();
        var packet = DeskPairingProtocol.seal(data, qr, hex.parseHex("000102030405060708090a0b"));
        assertEquals("006b000102030405060708090a0becd34ddf2c41417d1db98fa335e52810e2d88924b9d5c27b"
            + "c2405002827b8bd2ef2d71d9eec52965fbcd56637d838d022a9e03ea853c6f7e50f8fee206e9"
            + "6d6c192b701acdc657cb0a924dbd05ff9339d76af7f584da1e3e63dbb39e593263", hex.formatHex(packet.frame()));
        var ack = hex.parseHex("f6dac3f6831ca3dd1d404b480f88d90b");
        assertTrue(packet.acceptsBle(ack));
        ack[0]++;
        assertFalse(packet.acceptsBle(ack));
        assertFalse(packet.acceptsBle(new byte[15]));
        assertArrayEquals(hex.parseHex("010000076200000000"),
            DeskPairingProtocol.blePayload("", "", 1890, 0, new byte[0]));
        assertThrows(IllegalArgumentException.class, () -> DeskPairingProtocol.blePayload("", "", 1890, 0, invite));
        assertThrows(IllegalArgumentException.class, () ->
            DeskPairingProtocol.blePayload("家".repeat(11), "", 0xffff, 1800000000, invite));
    }

    @Test public void acceptsOnlyTheDeskWifiQr() {
        String qr = "WIFI:T:WPA;S:WebClock-Pair;P:ABCDLF234567;;";
        assertEquals("ABCDLF234567", DeskPairingProtocol.password(qr));
        assertNull(DeskPairingProtocol.password(qr + "\n"));
        assertNull(DeskPairingProtocol.password(qr.replace("WPA", "WPA2")));
        assertNull(DeskPairingProtocol.password(qr.replace("-Pair", "-Setup")));
        assertNull(DeskPairingProtocol.password(qr.replace('L', 'I')));
        assertNull(DeskPairingProtocol.password(qr.replace('L', 'O')));
        assertNull(DeskPairingProtocol.password(qr.replace('L', 'l')));
        assertNull(DeskPairingProtocol.password(qr.replace("567", "56")));
    }

    @Test public void matchesTheBinaryPacketAndExactAck() throws Exception {
        var hex = HexFormat.of();
        byte[] nonce = hex.parseHex("000102030405060708090a0b");
        byte[] payload = DeskPairingProtocol.payload("https://clock.example", "0123456789abcdef0123456789abcdef", "ABC234", "");
        var packet = DeskPairingProtocol.seal(payload, "ABCDEF234567", nonce);
        assertArrayEquals(hex.parseHex("000102030405060708090a0b576c1742b6943c1bb4c4aef02bebc40b4c212c461ba65aef9b93d3bc"
            + "126164c1f29a0f11e39dc9377591991e65810b1eb45bf7590567efb47ab5e58f2392071fdb0dccfdef76bb6ecd37d6c7e7817b"
            + "39193588f58c68ee22bd78df9cf40a188cf71f64ceca38faa7d45c"), packet.body());
        String ack = "cc4f76ff8304e46bef5d64bf7e61a3f75d41b9e4acf7fe77f61d19c1068f8402";
        assertTrue(packet.accepts(ack.getBytes(StandardCharsets.US_ASCII)));
        assertFalse(packet.accepts(ack.toUpperCase(Locale.ROOT).getBytes(StandardCharsets.US_ASCII)));
        assertFalse(packet.accepts((ack + "\n").getBytes(StandardCharsets.US_ASCII)));
        assertFalse(packet.accepts(("0" + ack.substring(1)).getBytes(StandardCharsets.US_ASCII)));
        nonce[0]++;
        assertFalse(DeskPairingProtocol.seal(payload, "ABCDEF234567", nonce).accepts(ack.getBytes(StandardCharsets.US_ASCII)));
    }

    @Test public void sendsTheLocalCaOnlyWhenPresent() {
        String url = "https://clock.local:8443", group = "0123456789abcdef0123456789abcdef", code = "ABC234";
        String ca = "AA+/".repeat(110);
        String publicPayload = new String(DeskPairingProtocol.payload(url, group, code, ""), StandardCharsets.UTF_8);
        String privatePayload = new String(DeskPairingProtocol.payload(url, group, code, ca), StandardCharsets.UTF_8);
        assertEquals(publicPayload.substring(0, publicPayload.length() - 1) + ",\"ca\":\"" + ca + "\"}", privatePayload);
    }

    @Test public void allowsAnEmptyGroupForUngroupedPairing() {
        String url = "https://clock.example", code = "ABC234";
        String encoded = new String(DeskPairingProtocol.payload(url, "", code, ""), StandardCharsets.UTF_8);
        assertEquals("{\"url\":\"https://clock.example\",\"group\":\"\",\"code\":\"ABC234\"}", encoded);
        assertThrows(IllegalArgumentException.class, () -> DeskPairingProtocol.payload(url, "invalid", code, ""));
    }
}
