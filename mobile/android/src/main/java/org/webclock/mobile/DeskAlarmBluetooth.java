package org.webclock.mobile;

import android.annotation.SuppressLint;
import android.bluetooth.BluetoothDevice;
import android.bluetooth.BluetoothGatt;
import android.bluetooth.BluetoothGattCallback;
import android.bluetooth.BluetoothGattCharacteristic;
import android.bluetooth.BluetoothManager;
import android.bluetooth.BluetoothProfile;
import android.bluetooth.le.BluetoothLeScanner;
import android.bluetooth.le.ScanCallback;
import android.bluetooth.le.ScanFilter;
import android.bluetooth.le.ScanResult;
import android.bluetooth.le.ScanSettings;
import android.content.Context;
import android.os.Build;
import android.os.Handler;
import android.os.ParcelUuid;
import java.io.ByteArrayOutputStream;
import java.nio.charset.StandardCharsets;
import java.util.Arrays;
import java.util.List;
import java.util.UUID;
import java.util.function.BiConsumer;
import org.json.JSONObject;

@SuppressLint("MissingPermission")
final class DeskAlarmBluetooth extends BluetoothGattCallback {
    private static final int IDLE_MS = 15_000;
    private static final UUID SERVICE = UUID.fromString("e621e329-2952-4cf8-9695-c47562aaee01");
    private static final UUID ALARM = UUID.fromString("e621e329-2952-4cf8-9695-c47562aaee03");
    private final Context context;
    private final Handler main;
    private final DeskAlarmKeys.Entry entry;
    private final byte[] request;
    private final BiConsumer<JSONObject, String> done;
    private final byte[] requestNonce = new byte[12];
    private final ByteArrayOutputStream response = new ByteArrayOutputStream();
    private BluetoothLeScanner scanner;
    private BluetoothGatt link;
    private BluetoothGattCharacteristic characteristic;
    private byte[] challenge;
    private byte[] frame;
    private int offset;
    private int responseLength;
    private boolean offsetWrite;
    private boolean closed;
    private final Runnable timeout = () -> fail("desk_alarm_unreachable");

    DeskAlarmBluetooth(Context context, Handler main, DeskAlarmKeys.Entry entry, byte[] request,
                       BiConsumer<JSONObject, String> done) {
        this.context = context;
        this.main = main;
        this.entry = entry;
        this.request = request;
        this.done = done;
    }

    void start() {
        try {
            var adapter = context.getSystemService(BluetoothManager.class).getAdapter();
            scanner = adapter.getBluetoothLeScanner();
            var filter = new ScanFilter.Builder().setServiceUuid(new ParcelUuid(SERVICE))
                .setDeviceName(entry.name()).build();
            scanner.startScan(List.of(filter), new ScanSettings.Builder()
                .setScanMode(ScanSettings.SCAN_MODE_LOW_LATENCY).build(), scan);
            armTimeout(25_000);
        } catch (RuntimeException unavailable) { fail("desk_alarm_bluetooth"); }
    }

    private final ScanCallback scan = new ScanCallback() {
        @Override public void onScanFailed(int error) { fail("desk_alarm_bluetooth"); }

        @Override public void onScanResult(int type, ScanResult result) {
            if (closed || link != null) return;
            try {
                scanner.stopScan(this);
                scanner = null;
                link = result.getDevice().connectGatt(context, false, DeskAlarmBluetooth.this,
                    BluetoothDevice.TRANSPORT_LE, BluetoothDevice.PHY_LE_1M_MASK, main);
                if (link == null) fail("desk_alarm_unreachable");
                else armTimeout(IDLE_MS);
            } catch (RuntimeException failure) { fail("desk_alarm_unreachable"); }
        }
    };

    private void armTimeout(int milliseconds) {
        main.removeCallbacks(timeout);
        main.postDelayed(timeout, milliseconds);
    }

    @Override public void onConnectionStateChange(BluetoothGatt gatt, int status, int state) {
        if (closed || link != gatt) return;
        try {
            if (status != BluetoothGatt.GATT_SUCCESS || state != BluetoothProfile.STATE_CONNECTED ||
                !gatt.discoverServices()) fail("desk_alarm_unreachable");
            else armTimeout(IDLE_MS);
        } catch (RuntimeException failure) { fail("desk_alarm_unreachable"); }
    }

    @Override public void onServicesDiscovered(BluetoothGatt gatt, int status) {
        if (closed || link != gatt || characteristic != null) return;
        var service = gatt.getService(SERVICE);
        if (status == BluetoothGatt.GATT_SUCCESS && service != null) characteristic = service.getCharacteristic(ALARM);
        int properties = BluetoothGattCharacteristic.PROPERTY_READ | BluetoothGattCharacteristic.PROPERTY_WRITE;
        if (characteristic == null || (characteristic.getProperties() & properties) != properties)
            fail("desk_alarm_unreachable");
        else {
            armTimeout(IDLE_MS);
            read();
        }
    }

    private void read() {
        if (closed) return;
        try {
            if (!link.readCharacteristic(characteristic)) fail("desk_alarm_unreachable");
        } catch (RuntimeException failure) { fail("desk_alarm_unreachable"); }
    }

    @SuppressWarnings("deprecation")
    private void write(byte[] bytes) {
        try {
            int type = BluetoothGattCharacteristic.WRITE_TYPE_DEFAULT;
            if (Build.VERSION.SDK_INT >= 33) {
                if (link.writeCharacteristic(characteristic, bytes, type) != 0) fail("desk_alarm_unreachable");
            } else {
                characteristic.setWriteType(type);
                if (!characteristic.setValue(bytes) || !link.writeCharacteristic(characteristic))
                    fail("desk_alarm_unreachable");
            }
        } catch (RuntimeException failure) { fail("desk_alarm_unreachable"); }
    }

    private void next() {
        if (offset < frame.length) {
            int end = Math.min(offset + DeskAlarmProtocol.CHUNK, frame.length);
            byte[] chunk = Arrays.copyOfRange(frame, offset, end);
            offset = end;
            write(chunk);
        } else {
            offsetWrite = true;
            int received = response.size();
            write(new byte[]{0, (byte) (received >> 8), (byte) received});
        }
    }

    @Override public void onCharacteristicWrite(BluetoothGatt gatt, BluetoothGattCharacteristic value, int status) {
        if (closed || link != gatt || characteristic != value) return;
        if (status != BluetoothGatt.GATT_SUCCESS) { fail("desk_alarm_unreachable"); return; }
        armTimeout(IDLE_MS);
        if (offsetWrite) read();
        else next();
    }

    @Override public void onCharacteristicRead(BluetoothGatt gatt, BluetoothGattCharacteristic value, byte[] bytes,
                                                int status) {
        if (closed || link != gatt || characteristic != value) return;
        if (status != BluetoothGatt.GATT_SUCCESS || bytes == null) { fail("desk_alarm_unreachable"); return; }
        try {
            if (challenge == null) {
                challenge = bytes.clone();
                DeskAlarmProtocol.RANDOM.nextBytes(requestNonce);
                frame = DeskAlarmProtocol.frame(entry.key(), challenge, requestNonce, request);
                armTimeout(IDLE_MS);
                next();
                return;
            }
            if (responseLength == 0 && bytes.length == 1 && bytes[0] == 0) {
                main.postDelayed(this::read, 80);
                return;
            }
            if (bytes.length == 0 || bytes.length > DeskAlarmProtocol.CHUNK) throw new IllegalArgumentException();
            if (responseLength == 0) {
                if (bytes.length < 2) throw new IllegalArgumentException();
                int length = (bytes[0] & 255) << 8 | (bytes[1] & 255);
                if (length <= 28 || length > DeskAlarmProtocol.MAX_REPLY) throw new IllegalArgumentException();
                responseLength = length + 2;
            }
            if (response.size() + bytes.length > responseLength) throw new IllegalArgumentException();
            response.write(bytes, 0, bytes.length);
            armTimeout(IDLE_MS);
            if (response.size() == responseLength) {
                byte[] envelope = Arrays.copyOfRange(response.toByteArray(), 2, responseLength);
                byte[] json = DeskAlarmProtocol.open(entry.key(), challenge, requestNonce, envelope);
                JSONObject result = new JSONObject(new String(json, StandardCharsets.UTF_8));
                close();
                done.accept(result, null);
            } else next();
        } catch (Exception invalid) { fail("desk_alarm_unreachable"); }
    }

    @SuppressWarnings("deprecation")
    @Override public void onCharacteristicRead(BluetoothGatt gatt, BluetoothGattCharacteristic value, int status) {
        if (Build.VERSION.SDK_INT < 33) onCharacteristicRead(gatt, value, value.getValue(), status);
    }

    private void fail(String error) {
        if (closed) return;
        close();
        done.accept(null, error);
    }

    void cancel() { fail("desk_scan_cancelled"); }

    private void close() {
        closed = true;
        main.removeCallbacks(timeout);
        Arrays.fill(entry.key(), (byte) 0);
        try { if (scanner != null) scanner.stopScan(scan); } catch (RuntimeException ignored) {}
        try { if (link != null) link.disconnect(); } catch (RuntimeException ignored) {}
        try { if (link != null) link.close(); } catch (RuntimeException ignored) {}
    }
}
