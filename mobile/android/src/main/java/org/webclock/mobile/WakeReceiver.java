package org.webclock.mobile;

import android.content.BroadcastReceiver;
import android.content.Context;
import android.content.Intent;
import android.util.Log;

public final class WakeReceiver extends BroadcastReceiver {
    @Override public void onReceive(Context context, Intent intent) {
        try {
            if (Wake.FIRE.equals(intent.getAction())) Wake.fire(context, intent);
            else if (Countdown.FIRE.equals(intent.getAction())) Countdown.fire(context, intent);
            else Wake.reconcile(context, true);
        } catch (Exception error) {
            Log.w("WebClock", "The local alarm could not be restored");
        }
    }
}
