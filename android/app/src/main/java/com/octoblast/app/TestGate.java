package com.octoblast.app;

import android.content.Context;
import android.content.pm.ApplicationInfo;
import android.content.pm.PackageManager;
import android.os.Bundle;

/**
 * AND-12: the one question every test hook of the app asks first: "is this the TEST app?". True only when BOTH hold:
 * the package is debuggable (the TEST APK is built with aapt2 --debug-mode / the Gradle debug type) AND the manifest says
 * {@code octoblast.channel = test} (manifest placeholder {@code channel} of the octoTest flavor; build_nogradle.sh does
 * the same by sed). The live APK is neither: it is a release build and its manifest says "live", so every test hook is
 * closed in it twice over, whatever extras an {@code am start} carries. Nothing here reads a file or the network.
 */
final class TestGate {
    private TestGate() {
    }

    static boolean open(Context c) {
        try {
            if ((c.getApplicationInfo().flags & ApplicationInfo.FLAG_DEBUGGABLE) == 0) return false;
            Bundle md = c.getPackageManager().getApplicationInfo(c.getPackageName(), PackageManager.GET_META_DATA).metaData;
            return md != null && "test".equals(md.getString("octoblast.channel"));
        } catch (Exception e) {
            return false;
        }
    }
}
