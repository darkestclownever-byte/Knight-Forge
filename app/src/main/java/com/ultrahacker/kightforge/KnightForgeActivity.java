package com.ultrahacker.kightforge;

import android.app.NativeActivity;
import android.content.Intent;
import android.content.pm.PackageManager;

/** NativeActivity subclass that forwards Android permission and sign-in results. */
public final class KnightForgeActivity extends NativeActivity {
    @Override
    public void onRequestPermissionsResult(int requestCode, String[] permissions,
                                           int[] grantResults) {
        super.onRequestPermissionsResult(requestCode, permissions, grantResults);
        if (requestCode == NetworkBridge.REQUEST_MICROPHONE_PERMISSION) {
            boolean granted = grantResults.length > 0 &&
                    grantResults[0] == PackageManager.PERMISSION_GRANTED;
            NetworkBridge.onMicrophonePermissionResult(granted);
        }
    }

    @Override
    protected void onActivityResult(int requestCode, int resultCode, Intent data) {
        super.onActivityResult(requestCode, resultCode, data);
        NetworkBridge.onActivityResult(this, requestCode, resultCode, data);
    }

    @Override
    protected void onPause() {
        NetworkBridge.onHostPaused();
        super.onPause();
    }

    @Override
    protected void onResume() {
        super.onResume();
        NetworkBridge.onHostResumed();
    }
}
