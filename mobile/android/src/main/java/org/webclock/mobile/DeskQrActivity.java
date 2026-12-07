package org.webclock.mobile;

import com.journeyapps.barcodescanner.CaptureActivity;

public final class DeskQrActivity extends CaptureActivity {
    @Override public void onBackPressed() {
        // ZXing also returns RESULT_CANCELED when the camera fails.
        setResult(RESULT_FIRST_USER);
        super.onBackPressed();
    }
}
