package com.octoblast.app;

import android.content.Context;
import android.content.SharedPreferences;
import android.security.keystore.KeyGenParameterSpec;
import android.security.keystore.KeyPermanentlyInvalidatedException;
import android.security.keystore.KeyProperties;
import android.util.Base64;
import android.util.Log;

import java.nio.charset.StandardCharsets;
import java.security.KeyStore;
import java.security.UnrecoverableKeyException;

import javax.crypto.AEADBadTagException;
import javax.crypto.Cipher;
import javax.crypto.KeyGenerator;
import javax.crypto.SecretKey;
import javax.crypto.spec.GCMParameterSpec;

/**
 * [3.7 Z-ANAHTAR] (docs/v37/Z-ANAHTAR.md) the player's own Claude key on Android. The system's AndroidKeyStore makes an AES key that never leaves it
 * (the phone's secure hardware where there is one); the Claude key lies encrypted with it (AES-GCM) in the app's own settings file octoblast_own_key.
 * An update of the app keeps both; removing the app removes both; the app is in no backup (allowBackup=false), and a copy of the file is worthless
 * on another phone, which has not the key of this one.
 * <p>
 * The native side is android/src/android_own_key.cpp, through OctoblastActivity.ownKey. Only class names of exceptions are logged.
 */
final class OwnKey {
    private static final String TAG = "octoblast", STORE = "AndroidKeyStore", PREFS = "octoblast_own_key", ALIAS = "octoblast.claude.";
    private static OwnKeyCall call;

    private OwnKey() {
    }

    private static byte[] ascii(String s) {
        return s.getBytes(StandardCharsets.US_ASCII);
    }

    private static SecretKey secret(String scope, boolean make) throws Exception {
        final KeyStore ks = KeyStore.getInstance(STORE);
        ks.load(null);
        final SecretKey k = (SecretKey) ks.getKey(ALIAS + scope, null);
        if (k != null || !make) return k;
        final KeyGenerator g = KeyGenerator.getInstance(KeyProperties.KEY_ALGORITHM_AES, STORE);
        g.init(new KeyGenParameterSpec.Builder(ALIAS + scope, KeyProperties.PURPOSE_ENCRYPT | KeyProperties.PURPOSE_DECRYPT)
                .setBlockModes(KeyProperties.BLOCK_MODE_GCM).setEncryptionPaddings(KeyProperties.ENCRYPTION_PADDING_NONE).setKeySize(256).build());
        return g.generateKey();
    }

    /** "none" | "locked" | "error" | "here" + the key's bytes */
    private static byte[] load(Context c, String scope) {
        final String kept = c.getSharedPreferences(PREFS, Context.MODE_PRIVATE).getString(scope, null);
        if (kept == null) return ascii("none");
        try {
            final SecretKey k = secret(scope, false);
            final String[] p = kept.split(":");
            if (k == null || p.length != 2) return ascii("locked");
            final Cipher x = Cipher.getInstance("AES/GCM/NoPadding");
            x.init(Cipher.DECRYPT_MODE, k, new GCMParameterSpec(128, Base64.decode(p[0], Base64.NO_WRAP)));
            final byte[] key = x.doFinal(Base64.decode(p[1], Base64.NO_WRAP)), out = new byte[4 + key.length];
            System.arraycopy(ascii("here"), 0, out, 0, 4);
            System.arraycopy(key, 0, out, 4, key.length);
            java.util.Arrays.fill(key, (byte) 0);
            return out;
        } catch (KeyPermanentlyInvalidatedException | UnrecoverableKeyException | AEADBadTagException e) {
            return ascii("locked");
        } catch (Exception e) {
            Log.e(TAG, "own key: read: " + e.getClass().getSimpleName());
            return ascii("error");
        }
    }

    private static boolean save(Context c, String scope, byte[] key) {
        try {
            final Cipher x = Cipher.getInstance("AES/GCM/NoPadding");
            x.init(Cipher.ENCRYPT_MODE, secret(scope, true));
            final String kept = Base64.encodeToString(x.getIV(), Base64.NO_WRAP) + ":" + Base64.encodeToString(x.doFinal(key), Base64.NO_WRAP);
            return c.getSharedPreferences(PREFS, Context.MODE_PRIVATE).edit().putString(scope, kept).commit();
        } catch (Exception e) {
            Log.e(TAG, "own key: write: " + e.getClass().getSimpleName());
            return false;
        }
    }

    private static boolean erase(Context c, String scope) {
        final SharedPreferences p = c.getSharedPreferences(PREFS, Context.MODE_PRIVATE);
        final boolean ok = p.edit().remove(scope).commit();
        try {
            final KeyStore ks = KeyStore.getInstance(STORE);
            ks.load(null);
            ks.deleteEntry(ALIAS + scope);
        } catch (Exception e) {
            Log.e(TAG, "own key: delete: " + e.getClass().getSimpleName());   // without the file it opens nothing
        }
        return ok;
    }

    /** load / save / erase: `a` = the scope, `b` = the key; start: `a` = "method\nurl\ntimeout ms\nkey", `b` = the body; poll: null = not yet; cancel */
    static synchronized byte[] run(Context c, String verb, byte[] a, byte[] b) {
        final String s = new String(a, StandardCharsets.UTF_8);
        switch (verb) {
            case "load": return load(c, s);
            case "save": return ascii(save(c, s, b) ? "ok" : "error");
            case "erase": return ascii(erase(c, s) ? "ok" : "error");
            case "start": {
                final String[] p = s.split("\n", 4);
                call = p.length == 4 ? OwnKeyCall.start(p[0], p[1], p[3], b, Integer.parseInt(p[2])) : null;
                return ascii(call != null ? "ok" : "error");
            }
            case "poll": {
                final byte[] r = call == null ? ascii("unsent\n0\n\n\n") : call.poll();
                if (r != null) call = null;
                return r;
            }
            case "cancel":
                if (call != null) call.cancel();
                return ascii("ok");
            default: return ascii("error");
        }
    }
}
