package com.ultrahacker.kightforge;

import android.app.NativeActivity;
import android.content.pm.PackageManager;

/** NativeActivity subclass that forwards the Android runtime mic permission result. */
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
