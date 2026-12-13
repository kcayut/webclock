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

import java.util.Arrays;
import java.util.List;
import java.util.UUID;
import java.util.function.BooleanSupplier;
import java.util.function.Consumer;
import java.util.function.Supplier;

// Permissions, foreground cancellation and the overall timeout belong to DeskPairing.
@SuppressLint("MissingPermission")
final class DeskBluetooth extends BluetoothGattCallback {
    private static final UUID SERVICE = UUID.fromString("e621e329-2952-4cf8-9695-c47562aaee01");
    private static final UUID PACKET = UUID.fromString("e621e329-2952-4cf8-9695-c47562aaee02");
    private final Context context;
    private final Handler main;
    private final Supplier<DeskPairingProtocol.Packet> prepare;
    private DeskPairingProtocol.Packet packet;
    private byte[] frame;
    private final BooleanSupplier allowed;
    private final Consumer<Boolean> done;
    private BluetoothLeScanner scanner;
    private BluetoothGatt link;
    private BluetoothGattCharacteristic characteristic;
    private boolean closed;
    private int offset;

    DeskBluetooth(Context context, Handler main, Supplier<DeskPairingProtocol.Packet> prepare,
                  BooleanSupplier allowed, Consumer<Boolean> done) {
        this.context = context;
        this.main = main;
        this.prepare = prepare;
        this.allowed = allowed;
        this.done = done;
    }

    void start(String name) {
        var adapter = context.getSystemService(BluetoothManager.class).getAdapter();
        scanner = adapter.getBluetoothLeScanner();
        var filter = new ScanFilter.Builder().setServiceUuid(new ParcelUuid(SERVICE)).setDeviceName(name).build();
        scanner.startScan(List.of(filter), new ScanSettings.Builder()
            .setScanMode(ScanSettings.SCAN_MODE_LOW_LATENCY).build(), scan);
    }

    private final ScanCallback scan = new ScanCallback() {
        @Override public void onScanFailed(int error) { if (!closed) done.accept(false); }

        @Override public void onScanResult(int type, ScanResult result) {
            if (closed || link != null || !allowed.getAsBoolean()) return;
            try {
                scanner.stopScan(this);
                scanner = null;
                link = result.getDevice().connectGatt(context, false, DeskBluetooth.this, BluetoothDevice.TRANSPORT_LE,
                    BluetoothDevice.PHY_LE_1M_MASK, main);
                if (link == null) done.accept(false);
            } catch (RuntimeException failure) { done.accept(false); }
        }
    };

    @Override public void onConnectionStateChange(BluetoothGatt gatt, int status, int state) {
        if (closed || link != gatt) return;
        try {
            if (status != BluetoothGatt.GATT_SUCCESS || state != BluetoothProfile.STATE_CONNECTED ||
                !gatt.discoverServices()) done.accept(false);
        } catch (RuntimeException failure) { done.accept(false); }
    }

    @Override public void onServicesDiscovered(BluetoothGatt gatt, int status) {
        if (closed || link != gatt || characteristic != null) return;
        var service = gatt.getService(SERVICE);
        if (status == BluetoothGatt.GATT_SUCCESS && service != null) characteristic = service.getCharacteristic(PACKET);
        if (characteristic == null || !allowed.getAsBoolean()) { done.accept(false); return; }
        try {
            packet = prepare.get();
            frame = packet.frame();
            next();
        } catch (RuntimeException invalid) { done.accept(false); }
    }

    @SuppressWarnings("deprecation")
    private void next() {
        if (!allowed.getAsBoolean()) return;
        try {
            if (offset == frame.length) {
                if (!link.readCharacteristic(characteristic)) done.accept(false);
                return;
            }
            int end = Math.min(offset + 20, frame.length);
            byte[] chunk = Arrays.copyOfRange(frame, offset, end);
            offset = end;
            int type = BluetoothGattCharacteristic.WRITE_TYPE_DEFAULT;
            if (Build.VERSION.SDK_INT >= 33) {
                if (link.writeCharacteristic(characteristic, chunk, type) != 0) done.accept(false);
            } else {
                characteristic.setWriteType(type);
                if (!characteristic.setValue(chunk) || !link.writeCharacteristic(characteristic)) done.accept(false);
            }
        } catch (RuntimeException failure) { done.accept(false); }
    }

    @Override public void onCharacteristicWrite(BluetoothGatt gatt, BluetoothGattCharacteristic value, int status) {
        if (closed || link != gatt || value != characteristic) return;
        if (status == BluetoothGatt.GATT_SUCCESS) next();
        else done.accept(false);
    }

    @Override public void onCharacteristicRead(BluetoothGatt gatt, BluetoothGattCharacteristic value, byte[] bytes,
                                                int status) {
        if (!closed && link == gatt && value == characteristic)
            done.accept(status == BluetoothGatt.GATT_SUCCESS && packet.acceptsBle(bytes));
    }

    @SuppressWarnings("deprecation")
    @Override public void onCharacteristicRead(BluetoothGatt gatt, BluetoothGattCharacteristic value, int status) {
        if (Build.VERSION.SDK_INT < 33) onCharacteristicRead(gatt, value, value.getValue(), status);
    }

    boolean submitted() { return frame != null && offset == frame.length; }

    void close() {
        closed = true;
        try { if (scanner != null) scanner.stopScan(scan); } catch (RuntimeException ignored) {}
        try { if (link != null) link.disconnect(); } catch (RuntimeException ignored) {}
        try { if (link != null) link.close(); } catch (RuntimeException ignored) {}
    }
}
