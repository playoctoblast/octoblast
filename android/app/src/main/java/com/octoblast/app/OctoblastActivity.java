package com.octoblast.app;

import android.content.ActivityNotFoundException;
import android.content.ClipData;
import android.content.Intent;
import android.content.Context;
import android.content.SharedPreferences;
import android.Manifest;
import android.content.pm.PackageManager;
import android.media.AudioDeviceCallback;
import android.media.AudioDeviceInfo;
import android.media.AudioManager;
import android.content.pm.ApplicationInfo;
import android.graphics.Color;
import android.net.ConnectivityManager;
import android.net.Network;
import android.net.NetworkCapabilities;
import android.net.NetworkRequest;
import android.net.Uri;
import android.net.wifi.WifiManager;
import android.os.Build;
import android.os.Bundle;
import android.os.Handler;
import android.os.Looper;
import android.util.Log;
import android.view.Display;
import android.view.InputDevice;
import android.view.Surface;
import android.view.SurfaceHolder;
import android.view.DisplayCutout;
import android.view.RoundedCorner;
import android.view.View;
import android.view.Window;
import android.view.WindowInsets;
import android.view.WindowInsetsController;
import android.view.WindowManager;

import org.libsdl.app.SDLActivity;

import java.io.File;
import java.io.IOException;
import java.util.ArrayList;
import java.util.HashSet;
import java.util.List;
import java.util.Set;

/**
 * The app's only activity: SDL's activity with this app's library list (libSDL2.so, then libmain.so) and the phone's
 * window rules (AND-3, docs/v35/AND-3.md):
 * <ul>
 * <li>full screen: the system bars stay hidden (immersive; a swipe shows them for a moment over the picture), the
 * surface reaches every edge (edge-to-edge, short-edge cutout mode);</li>
 * <li>a safe area: the surface's parent is padded by the display cutout (the notch) and by the part of the rounded
 * corners that would cut the UI, so nothing the app draws is hidden at any edge (owner's note, AND_SAHIP_NOTLARI);</li>
 * <li>the back button belongs to the app (SDL_HINT_ANDROID_TRAP_BACK_BUTTON, set by the native side; ruling s51);</li>
 * <li>a finished activity ends its process, so a second start never meets the native library's state of the first;</li>
 * <li>AND-7: Kurulum's "Dosya seç" opens the system's document picker (Storage Access Framework, several files at once, no
 * storage permission); the chosen files are copied into the app's own folder ({@link SetupFiles}) and handed to the
 * shared Kurulum code as dropped files; the app asks the system for a 60 Hz-compatible display rate for its surface
 * ({@link #requestFrameRate});</li>
 * <li>debuggable (TEST) builds only: {@code am start ... --es octoblast_test npe|stack} throws and catches a Java
 * exception that ART raises from a fault signal (an implicit null check, a stack overflow) while the emulation's JIT and
 * its fault handler run: the acceptance check "a Java-side exception is handled while the JIT is active".</li>
 * <li>AND-8: in a network room a Wi-Fi low-latency lock (API 29+; high-performance before) keeps the phone's Wi-Fi power
 * saving from holding packets back, and on the LAN list a MulticastLock lets the broadcast traffic of the discovery through;
 * both follow the screen the native UI draws ({@link #nativeNetActivity}) and ask the player for nothing. The native LAN
 * screen also learns whether a Wi-Fi or Ethernet link is up ({@link #nativeLanLink}).</li>
 * </ul>
 */
public class OctoblastActivity extends SDLActivity {
    private static final String TAG = "octoblast";

    @Override
    protected String[] getLibraries() {
        return new String[] { "SDL2", "main" };
    }

    @Override
    protected void onCreate(Bundle savedInstanceState) {
        applyTestEnv(getIntent());   // AND-12: before SDL's native thread exists, so the app's own getenv() sees the settings
        super.onCreate(savedInstanceState);
        Window w = getWindow();
        if (Build.VERSION.SDK_INT >= 28) {
            WindowManager.LayoutParams lp = w.getAttributes();
            lp.layoutInDisplayCutoutMode = WindowManager.LayoutParams.LAYOUT_IN_DISPLAY_CUTOUT_MODE_SHORT_EDGES;
            w.setAttributes(lp);
        }
        if (mLayout != null) {
            mLayout.setBackgroundColor(Color.BLACK);
            mLayout.setOnApplyWindowInsetsListener(new View.OnApplyWindowInsetsListener() {
                @Override
                public WindowInsets onApplyWindowInsets(View v, WindowInsets insets) {
                    applySafeArea(v, insets);
                    return insets;
                }
            });
        }
        hideSystemBars();
        watchKeyboard();
        watchHardwareKeyboard();   // 3.7 Y-CILA (Y-MOB-2, Y-MOB-3)
        watchSurfaceForFrameRate();
        SetupFiles.pruneAtStart(getApplicationContext());
        handleTestIntent(getIntent());
        startNet();
        sInst = this;
        startVoice();
    }

    // ---- AND-10: the microphone for voice chat (docs/v35/AND-10.md) ------------------------------------------------------------
    // The capture itself is native (android_voice.cpp: an AAudio input stream behind the unchanged shared voice host). This side
    // owns what only Java can do: the RECORD_AUDIO permission (asked the first time voice is used or switched on, never at start;
    // the card is the UI's), the app's system settings page, the audio route (speaker / wired / Bluetooth) and the audio-state
    // proof lines. The audio mode stays MODE_NORMAL and no audio focus is requested: the game's sound is not ducked.
    private static native void nativeVoicePermResult(boolean granted);
    private static native void nativeVoiceRoute(int kind);
    private static native void nativeVoicePoll();

    private static final int REQ_MIC = 7710;
    private static final long VOICE_POLL_MS = 150;
    private static OctoblastActivity sInst;
    private final Handler voiceHandler = new Handler(Looper.getMainLooper());
    private AudioDeviceCallback voiceRouteCallback;
    private int voiceRouteShown = -1;

    private final Runnable voicePoll = new Runnable() {
        @Override
        public void run() {
            try {
                nativeVoicePoll();
            } catch (UnsatisfiedLinkError e) {
                // the native library is not there (SDL shows its own error)
            }
            voiceHandler.postDelayed(this, VOICE_POLL_MS);
        }
    };

    private void startVoice() {
        voiceHandler.postDelayed(voicePoll, VOICE_POLL_MS);
        try {
            final AudioManager am = (AudioManager) getSystemService(Context.AUDIO_SERVICE);
            if (am != null) {
                voiceRouteCallback = new AudioDeviceCallback() {
                    @Override
                    public void onAudioDevicesAdded(AudioDeviceInfo[] added) {
                        reportRoute();
                    }

                    @Override
                    public void onAudioDevicesRemoved(AudioDeviceInfo[] removed) {
                        reportRoute();
                    }
                };
                am.registerAudioDeviceCallback(voiceRouteCallback, voiceHandler);
                reportRoute();
            }
        } catch (RuntimeException e) {
            Log.w(TAG, "voice: no audio device callback: " + e);
        }
    }

    private void stopVoice() {
        voiceHandler.removeCallbacks(voicePoll);
        try {
            AudioManager am = (AudioManager) getSystemService(Context.AUDIO_SERVICE);
            if (am != null && voiceRouteCallback != null) am.unregisterAudioDeviceCallback(voiceRouteCallback);
        } catch (RuntimeException e) {
            Log.w(TAG, "voice: unregister: " + e);
        }
        voiceRouteCallback = null;
        sInst = null;
    }

    /** where the sound goes: 1 speaker, 2 wired headset, 3 Bluetooth, 4 earpiece, 5 USB (the first output that is not the built-in) */
    private int routeKind() {
        AudioManager am = (AudioManager) getSystemService(Context.AUDIO_SERVICE);
        if (am == null) return 0;
        boolean wired = false, bt = false, usb = false, speaker = false, ear = false;
        for (AudioDeviceInfo d : am.getDevices(AudioManager.GET_DEVICES_OUTPUTS)) {
            switch (d.getType()) {
                case AudioDeviceInfo.TYPE_BLUETOOTH_A2DP:
                case AudioDeviceInfo.TYPE_BLUETOOTH_SCO:
                case 26:   // TYPE_BLE_HEADSET (API 31)
                case 27:   // TYPE_BLE_SPEAKER (API 31)
                    bt = true;
                    break;
                case AudioDeviceInfo.TYPE_WIRED_HEADSET:
                case AudioDeviceInfo.TYPE_WIRED_HEADPHONES:
                    wired = true;
                    break;
                case AudioDeviceInfo.TYPE_USB_HEADSET:
                case AudioDeviceInfo.TYPE_USB_DEVICE:
                    usb = true;
                    break;
                case AudioDeviceInfo.TYPE_BUILTIN_SPEAKER:
                    speaker = true;
                    break;
                case AudioDeviceInfo.TYPE_BUILTIN_EARPIECE:
                    ear = true;
                    break;
                default:
                    break;
            }
        }
        return bt ? 3 : wired ? 2 : usb ? 5 : speaker ? 1 : ear ? 4 : 0;
    }

    private void reportRoute() {
        final int k = routeKind();
        if (k == voiceRouteShown) return;
        voiceRouteShown = k;
        Log.i(TAG, "voice: audio route " + k + " (1 speaker, 2 wired, 3 bluetooth, 4 earpiece, 5 usb); " + voiceAudioState());
        try {
            nativeVoiceRoute(k);
        } catch (UnsatisfiedLinkError e) {
            Log.w(TAG, "voice: route: native side not ready: " + e);
        }
    }

    // ---- called from the native side (android_voice.cpp), any thread ----
    /** 0 granted, 1 not asked yet, 2 denied (the system will ask again), 3 denied for good (only the settings page can allow it) */
    public static int voiceAskState() {
        final OctoblastActivity a = sInst;
        if (a == null) return 1;
        if (a.checkSelfPermission(Manifest.permission.RECORD_AUDIO) == PackageManager.PERMISSION_GRANTED) return 0;
        SharedPreferences sp = a.getSharedPreferences("octoblast_voice", Context.MODE_PRIVATE);
        if (!sp.getBoolean("mic_asked", false)) return 1;
        return a.shouldShowRequestPermissionRationale(Manifest.permission.RECORD_AUDIO) ? 2 : 3;
    }

    public static void voiceRequestPermission() {
        final OctoblastActivity a = sInst;
        if (a == null) return;
        a.runOnUiThread(new Runnable() {
            @Override
            public void run() {
                a.getSharedPreferences("octoblast_voice", Context.MODE_PRIVATE).edit().putBoolean("mic_asked", true).apply();
                Log.i(TAG, "voice: asking RECORD_AUDIO (system dialog)");
                a.requestPermissions(new String[] { Manifest.permission.RECORD_AUDIO }, REQ_MIC);
            }
        });
    }

    public static void voiceOpenSettings() {
        final OctoblastActivity a = sInst;
        if (a == null) return;
        a.runOnUiThread(new Runnable() {
            @Override
            public void run() {
                try {
                    Intent i = new Intent(android.provider.Settings.ACTION_APPLICATION_DETAILS_SETTINGS, Uri.parse("package:" + a.getPackageName()));
                    Log.i(TAG, "voice: opening the app's system settings");
                    a.startActivity(i);
                } catch (ActivityNotFoundException e) {
                    Log.w(TAG, "voice: no settings page: " + e);
                }
            }
        });
    }

    /** the audio state the game's sound depends on; mode must stay 0 (MODE_NORMAL) while voice runs: the proof lines of AND-10 */
    public static String voiceAudioState() {
        final OctoblastActivity a = sInst;
        if (a == null) return "no activity";
        AudioManager am = (AudioManager) a.getSystemService(Context.AUDIO_SERVICE);
        if (am == null) return "no audio manager";
        StringBuilder b = new StringBuilder();
        final int mode = am.getMode();
        b.append("mode=").append(mode).append(mode == AudioManager.MODE_NORMAL ? " (normal)" : " (NOT NORMAL: the game's sound may be affected)");
        b.append(" music=").append(am.getStreamVolume(AudioManager.STREAM_MUSIC)).append('/').append(am.getStreamMaxVolume(AudioManager.STREAM_MUSIC));
        b.append(" speakerphone=").append(am.isSpeakerphoneOn()).append(" btSco=").append(am.isBluetoothScoOn());
        b.append(" micMuted=").append(am.isMicrophoneMute());
        b.append(" route=").append(a.routeKind());
        if (Build.VERSION.SDK_INT >= 31) {
            AudioDeviceInfo c = am.getCommunicationDevice();
            b.append(" commDevice=").append(c == null ? "none" : String.valueOf(c.getType()));
        }
        return b.toString();
    }

    @Override
    public void onRequestPermissionsResult(int requestCode, String[] permissions, int[] grantResults) {
        if (requestCode == Gallery.REQ_STORAGE) {   // [3.7 P-GALERI]
            Gallery.answered(getApplicationContext(), grantResults);
            return;
        }
        if (requestCode != REQ_MIC) {
            super.onRequestPermissionsResult(requestCode, permissions, grantResults);
            return;
        }
        final boolean ok = grantResults != null && grantResults.length > 0 && grantResults[0] == PackageManager.PERMISSION_GRANTED;
        Log.i(TAG, "voice: RECORD_AUDIO " + (ok ? "granted" : "denied") + " (can ask again: "
                + (!ok && shouldShowRequestPermissionRationale(Manifest.permission.RECORD_AUDIO)) + ")");
        try {
            nativeVoicePermResult(ok);
        } catch (UnsatisfiedLinkError e) {
            Log.w(TAG, "voice: permission result: native side not ready: " + e);
        }
    }

    // ---- AND-8: the radio locks and the LAN link -----------------------------------------------------------------------------
    /** what the UI does on the network (app20/ui/net_activity.h): 0 none, 1 the LAN list, 2 a network room, 3 this phone hosts a
     *  LAN room (AND-9: its in-process server runs; both locks); -1 = locks off (TEST) */
    private static native int nativeNetActivity();
    /** a Wi-Fi or Ethernet network is up (also one without internet) */
    private static native void nativeLanLink(boolean up);

    private static final long NET_POLL_MS = 500;
    private final Handler netHandler = new Handler(Looper.getMainLooper());
    private WifiManager.WifiLock roomLock;
    private WifiManager.MulticastLock searchLock;
    private String roomLockMode = "none";
    private int netShown = -2;
    private final Set<Network> lanNets = new HashSet<Network>();
    private ConnectivityManager.NetworkCallback lanCallback;
    private boolean lanReported;
    private long netStartMs;

    private final Runnable netPoll = new Runnable() {
        @Override
        public void run() {
            int a;
            try {
                a = nativeNetActivity();
            } catch (UnsatisfiedLinkError e) {
                a = 0;   // the native library is not there (SDL shows its own error)
            }
            applyNet(a);
            if (!lanReported && System.currentTimeMillis() - netStartMs > 1500) reportLan();   // no Wi-Fi at all: no callback ever comes
            netHandler.postDelayed(this, NET_POLL_MS);
        }
    };

    private void startNet() {
        netStartMs = System.currentTimeMillis();
        try {
            WifiManager wm = (WifiManager) getApplicationContext().getSystemService(WIFI_SERVICE);
            if (wm != null) {
                final boolean low = Build.VERSION.SDK_INT >= 29;
                roomLock = wm.createWifiLock(low ? WifiManager.WIFI_MODE_FULL_LOW_LATENCY : WifiManager.WIFI_MODE_FULL_HIGH_PERF, "octoblast:room");
                roomLock.setReferenceCounted(false);
                roomLockMode = low ? "low latency" : "high performance";
                searchLock = wm.createMulticastLock("octoblast:lan");
                searchLock.setReferenceCounted(false);
            }
        } catch (RuntimeException e) {
            Log.w(TAG, "net: no Wi-Fi locks: " + e);
        }
        try {
            ConnectivityManager cm = (ConnectivityManager) getSystemService(CONNECTIVITY_SERVICE);
            if (cm != null) {
                NetworkRequest req = new NetworkRequest.Builder()
                        .addTransportType(NetworkCapabilities.TRANSPORT_WIFI)
                        .addTransportType(NetworkCapabilities.TRANSPORT_ETHERNET)
                        .removeCapability(NetworkCapabilities.NET_CAPABILITY_INTERNET)   // a Wi-Fi without internet is a LAN too
                        .build();
                lanCallback = new ConnectivityManager.NetworkCallback() {
                    @Override
                    public void onAvailable(Network n) {
                        synchronized (lanNets) {
                            lanNets.add(n);
                        }
                        reportLan();
                    }

                    @Override
                    public void onLost(Network n) {
                        synchronized (lanNets) {
                            lanNets.remove(n);
                        }
                        reportLan();
                    }
                };
                cm.registerNetworkCallback(req, lanCallback);
            }
        } catch (RuntimeException e) {
            Log.w(TAG, "net: no network callback: " + e);
        }
        netHandler.postDelayed(netPoll, NET_POLL_MS);
    }

    private void reportLan() {
        final boolean up;
        synchronized (lanNets) {
            up = !lanNets.isEmpty();
        }
        lanReported = true;
        Log.i(TAG, "net: LAN link " + (up ? "up" : "down"));
        try {
            nativeLanLink(up);
        } catch (UnsatisfiedLinkError e) {
            Log.w(TAG, "net: LAN link: native side not ready: " + e);
        }
    }

    private void applyNet(int a) {
        final boolean room = a == 2 || a == 3, search = a == 1 || a == 3;   // AND-9: 3 = hosting, both locks
        try {
            if (roomLock != null && room != roomLock.isHeld()) {
                if (room) roomLock.acquire();
                else roomLock.release();
            }
            if (searchLock != null && search != searchLock.isHeld()) {
                if (search) searchLock.acquire();
                else searchLock.release();
            }
        } catch (RuntimeException e) {
            Log.w(TAG, "net: lock change failed: " + e);
        }
        if (a != netShown) {
            netShown = a;
            Log.i(TAG, "net: activity " + (a == 3 ? "host (own LAN server)" : a == 2 ? "room" : a == 1 ? "lan list" : a == -1 ? "locks off (test)" : "none") + ": Wi-Fi "
                    + roomLockMode + " lock " + (roomLock != null && roomLock.isHeld() ? "held" : "not held") + ", multicast lock "
                    + (searchLock != null && searchLock.isHeld() ? "held" : "not held"));
        }
    }

    private void stopNet() {
        netHandler.removeCallbacks(netPoll);
        applyNet(0);
        try {
            ConnectivityManager cm = (ConnectivityManager) getSystemService(CONNECTIVITY_SERVICE);
            if (cm != null && lanCallback != null) cm.unregisterNetworkCallback(lanCallback);
        } catch (RuntimeException e) {
            Log.w(TAG, "net: unregister: " + e);
        }
        lanCallback = null;
    }

    // ---- MUI-2: the soft keyboard's height for the room chat ----------------------------------------------------------------
    /** the keyboard's height in pixels over the window's bottom (0 = hidden); the native host lifts the chat over it */
    private static native void nativeKeyboardInset(int px);

    private int lastKeyboardInset = -1;

    private void watchKeyboard() {
        final View decor = getWindow().getDecorView();
        decor.setOnApplyWindowInsetsListener(new View.OnApplyWindowInsetsListener() {
            @Override
            public WindowInsets onApplyWindowInsets(View v, WindowInsets insets) {
                int ime = 0;
                if (Build.VERSION.SDK_INT >= 30) {
                    if (insets.isVisible(WindowInsets.Type.ime())) ime = insets.getInsets(WindowInsets.Type.ime()).bottom;
                } else {
                    // before API 30 the keyboard is the system window inset at the bottom (the navigation bar is hidden)
                    int b = insets.getSystemWindowInsetBottom();
                    ime = b > v.getHeight() * 15 / 100 ? b : 0;
                }
                if (ime != lastKeyboardInset) {
                    lastKeyboardInset = ime;
                    Log.i(TAG, "keyboard inset " + ime + " px");
                    try {
                        nativeKeyboardInset(ime);
                    } catch (UnsatisfiedLinkError e) {
                        Log.w(TAG, "keyboard inset: native side not ready: " + e);
                    }
                }
                return v.onApplyWindowInsets(insets);
            }
        });
    }

    // ---- 3.7 Y-CILA (Y-MOB-2, Y-MOB-3): a hardware keyboard attached now --------------------------------------------------
    /** true while a hardware keyboard is attached; the native host shows the keyboard page of Kontroller only then */
    private static native void nativeHardwareKeyboard(boolean attached);

    private android.hardware.input.InputManager.InputDeviceListener keyboardListener;
    private int lastHardwareKeyboard = -1;

    /** a real keyboard: not virtual (the on-screen keyboard's device), alphabetic (a pad or remote that sends arrow keys is not),
     *  and not a game pad or joystick that also reports keys */
    static boolean isHardwareKeyboard(InputDevice d) {
        if (d == null || d.isVirtual()) return false;
        final int s = d.getSources();
        if ((s & InputDevice.SOURCE_KEYBOARD) != InputDevice.SOURCE_KEYBOARD) return false;
        if (d.getKeyboardType() != InputDevice.KEYBOARD_TYPE_ALPHABETIC) return false;
        if ((s & InputDevice.SOURCE_GAMEPAD) == InputDevice.SOURCE_GAMEPAD) return false;
        if ((s & InputDevice.SOURCE_JOYSTICK) == InputDevice.SOURCE_JOYSTICK) return false;
        return true;
    }

    private void reportHardwareKeyboard() {
        boolean any = false;
        for (int id : InputDevice.getDeviceIds()) {
            if (isHardwareKeyboard(InputDevice.getDevice(id))) {
                any = true;
                break;
            }
        }
        final int now = any ? 1 : 0;
        if (now == lastHardwareKeyboard) return;
        lastHardwareKeyboard = now;
        Log.i(TAG, "hardware keyboard " + (any ? "attached" : "none"));
        try {
            nativeHardwareKeyboard(any);
        } catch (UnsatisfiedLinkError e) {
            Log.w(TAG, "hardware keyboard: native side not ready: " + e);
            lastHardwareKeyboard = -1;   // told again at the next change or resume
        }
    }

    private void watchHardwareKeyboard() {
        final android.hardware.input.InputManager im =
                (android.hardware.input.InputManager) getSystemService(Context.INPUT_SERVICE);
        if (im != null && keyboardListener == null) {
            keyboardListener = new android.hardware.input.InputManager.InputDeviceListener() {
                @Override public void onInputDeviceAdded(int id) { reportHardwareKeyboard(); }
                @Override public void onInputDeviceRemoved(int id) { reportHardwareKeyboard(); }
                @Override public void onInputDeviceChanged(int id) { reportHardwareKeyboard(); }
            };
            im.registerInputDeviceListener(keyboardListener, null);   // null: this (main) thread's looper
        }
        reportHardwareKeyboard();
    }

    private void unwatchHardwareKeyboard() {
        final android.hardware.input.InputManager im =
                (android.hardware.input.InputManager) getSystemService(Context.INPUT_SERVICE);
        if (im != null && keyboardListener != null) im.unregisterInputDeviceListener(keyboardListener);
        keyboardListener = null;
    }

    // ---- AND-7: Kurulum's file picker -----------------------------------------------------------------------------------
    private static final int REQ_SETUP_PICK = 0x0A7D;

    /** the answer of the picker (copied, as absolute paths) goes to the native side, which hands each file to the Kurulum as a dropped file */
    private static native void nativeSetupFilesPicked(String[] paths);

    /** Called from the native host (SDL thread): opens the system's document picker for the Kurulum's files. The answer comes
     *  later through {@link #onActivityResult}; nothing blocks, so SDL's pause / resume around the picker is undisturbed. */
    public boolean pickSetupFiles(String title) {
        runOnUiThread(new Runnable() {
            @Override
            public void run() {
                try {
                    Intent i = new Intent(Intent.ACTION_OPEN_DOCUMENT);
                    i.addCategory(Intent.CATEGORY_OPENABLE);
                    i.setType("*/*");
                    i.putExtra(Intent.EXTRA_ALLOW_MULTIPLE, true);
                    startActivityForResult(i, REQ_SETUP_PICK);
                } catch (ActivityNotFoundException | SecurityException e) {
                    Log.e(TAG, "setup: no document picker: " + e);
                }
            }
        });
        return true;
    }

    // ---- EVT-2: "Takvime ekle" hands the event's .ics file to the system's calendar ---------------------------------------------
    /** Called from the native host (SDL thread). {@code path} must be a file of {@code files/events/} named octoblast-<8 hex>.ics;
     *  true = the intent was queued on the UI thread (the answer of the calendar app itself never comes back). ACTION_VIEW with the
     *  content URI of {@link CalendarProvider} opens the calendar app's import; with none, the system's share chooser takes it. */
    public boolean shareCalendarFile(String path, String mime) {
        final File f;
        try {
            f = new File(path).getCanonicalFile();
            if (!f.getParentFile().equals(new File(getFilesDir(), "events").getCanonicalFile())) return false;
        } catch (IOException e) {
            return false;
        }
        if (!f.getName().matches("octoblast-[0-9a-f]{8}\\.ics") || !f.isFile()) return false;
        final Uri uri = Uri.parse("content://" + getPackageName() + ".calendar/events/" + f.getName());
        final String type = "text/calendar";
        runOnUiThread(new Runnable() {
            @Override
            public void run() {
                try {
                    Intent v = new Intent(Intent.ACTION_VIEW);
                    v.setDataAndType(uri, type);
                    v.addFlags(Intent.FLAG_GRANT_READ_URI_PERMISSION);
                    startActivity(v);
                } catch (ActivityNotFoundException e) {
                    try {
                        Intent s = new Intent(Intent.ACTION_SEND);
                        s.setType(type);
                        s.putExtra(Intent.EXTRA_STREAM, uri);
                        s.addFlags(Intent.FLAG_GRANT_READ_URI_PERMISSION);
                        Intent c = Intent.createChooser(s, null);
                        c.addFlags(Intent.FLAG_GRANT_READ_URI_PERMISSION);
                        startActivity(c);
                    } catch (RuntimeException e2) {
                        Log.e(TAG, "calendar: nothing takes the .ics file: " + e2);
                    }
                } catch (RuntimeException e) {
                    Log.e(TAG, "calendar: could not open the .ics file: " + e);
                }
            }
        });
        return true;
    }

    /** [3.7 Z-ANAHTAR] Called from the native side (android_own_key.cpp), a worker's thread: {@link OwnKey} */
    public byte[] ownKey(String verb, byte[] a, byte[] b) {
        return OwnKey.run(getApplicationContext(), verb, a, b);
    }

    // ---- [3.7 P-GALERI]: finished videos are in the gallery ({@link Gallery}) -------------------------------------------------------
    /** Called from the native side (android_gallery.cpp), SDL's thread or the video job's; the answer, "!text" = an error */
    public String gallery(String verb, String arg) {
        final Context c = getApplicationContext();
        switch (verb) {
            case "access": return String.valueOf(Gallery.access(c));
            case "ask": Gallery.ask(this); return "";
            case "space_dir": return Gallery.spaceDir();
            case "tidy": Gallery.tidy(c, arg); return "";
            case "opened": Gallery.opened(this); return "";
            case "take_moved": return String.valueOf(Gallery.takeMoved());
            case "take_short": return String.valueOf(Gallery.takeShort());   // [3.7 P-CILA4]
            case "create": return Gallery.create(c, arg);
            case "publish": return Gallery.publish(c, arg);
            case "discard": Gallery.discard(c, arg); return "";
            default: return "!unknown";
        }
    }

    // ---- [3.7 P-KLIP]: the replay player's clip goes to the system's share sheet ---------------------------------------------------
    /** Called from the native host (SDL thread). {@code id} is a video's address in the gallery ({@link Gallery#publish}); true = the chooser
     *  was queued on the UI thread (what the player picks never comes back). */
    public boolean shareClipFile(String id, String mime) {
        final Uri uri = Gallery.shareable(this, id);
        if (uri == null) return false;
        runOnUiThread(new Runnable() {
            @Override
            public void run() {
                try {
                    Intent s = new Intent(Intent.ACTION_SEND);
                    s.setType("video/mp4");
                    s.putExtra(Intent.EXTRA_STREAM, uri);
                    s.setClipData(ClipData.newRawUri(null, uri));
                    s.addFlags(Intent.FLAG_GRANT_READ_URI_PERMISSION);
                    Intent c = Intent.createChooser(s, null);
                    c.addFlags(Intent.FLAG_GRANT_READ_URI_PERMISSION);
                    startActivity(c);
                } catch (RuntimeException e) {
                    Log.e(TAG, "clip: nothing takes the .mp4 file: " + e);
                }
            }
        });
        return true;
    }

    @Override
    protected void onActivityResult(int requestCode, int resultCode, Intent data) {
        super.onActivityResult(requestCode, resultCode, data);
        if (requestCode != REQ_SETUP_PICK) return;
        if (resultCode != RESULT_OK || data == null) {
            Log.i(TAG, "setup: the picker was closed without a file");
            return;
        }
        List<Uri> uris = new ArrayList<Uri>();
        ClipData cd = data.getClipData();
        if (cd != null) {
            for (int i = 0; i < cd.getItemCount(); i++) uris.add(cd.getItemAt(i).getUri());
        } else if (data.getData() != null) {
            uris.add(data.getData());
        }
        deliverSetupFiles(uris);
    }

    /** copies the URIs on a worker thread (a 64 MB game file takes a second or two), then tells the native side */
    private void deliverSetupFiles(final List<Uri> uris) {
        final android.content.Context ctx = getApplicationContext();
        Thread t = new Thread(new Runnable() {
            @Override
            public void run() {
                List<String> paths = SetupFiles.stage(ctx, uris);
                Log.i(TAG, "setup: " + paths.size() + " of " + uris.size() + " picked files copied");
                if (!paths.isEmpty()) nativeSetupFilesPicked(paths.toArray(new String[0]));
            }
        }, "octoblast-setup-copy");
        t.start();
    }

    // ---- AND-7: the display rate -------------------------------------------------------------------------------------------
    /** how the app asks for its display rate: "surface60" (Surface.setFrameRate 60, default compatibility: the system may
     *  show it at 60 or a multiple), "mode60" / "mode120" (the display mode of that rate, same size), "none". TEST builds can
     *  change it per start (--es octoblast_fps ...); the product value is the one chosen from the phone's measurement
     *  (docs/v35/AND-7.md). */
    private static String sFpsMode = "surface60";

    private void watchSurfaceForFrameRate() {
        if (mSurface == null) return;
        mSurface.getHolder().addCallback(new SurfaceHolder.Callback() {
            @Override
            public void surfaceCreated(SurfaceHolder holder) {
                applyFrameRate(holder.getSurface());
            }

            @Override
            public void surfaceChanged(SurfaceHolder holder, int format, int width, int height) {
                applyFrameRate(holder.getSurface());
            }

            @Override
            public void surfaceDestroyed(SurfaceHolder holder) {}
        });
    }

    private void requestFrameRate() {
        applyFrameRate(null);
    }

    private void applyFrameRate(Surface s) {
        String mode = sFpsMode;
        if ("none".equals(mode)) return;
        try {
            if ("surface60".equals(mode)) {
                if (s == null) s = getNativeSurface();
                if (s != null && s.isValid() && Build.VERSION.SDK_INT >= 30) {
                    if (Build.VERSION.SDK_INT >= 31) {
                        s.setFrameRate(60f, Surface.FRAME_RATE_COMPATIBILITY_DEFAULT, Surface.CHANGE_FRAME_RATE_ALWAYS);
                    } else {
                        s.setFrameRate(60f, Surface.FRAME_RATE_COMPATIBILITY_DEFAULT);
                    }
                    Log.i(TAG, "fps: Surface.setFrameRate(60)");
                }
            } else if (mode.startsWith("mode") && Build.VERSION.SDK_INT >= 23) {
                final float want = "mode120".equals(mode) ? 120f : 60f;
                Display d = getWindowManager().getDefaultDisplay();
                Display.Mode cur = d.getMode();
                int id = 0;
                for (Display.Mode m : d.getSupportedModes()) {
                    if (m.getPhysicalWidth() == cur.getPhysicalWidth() && m.getPhysicalHeight() == cur.getPhysicalHeight()
                            && Math.abs(m.getRefreshRate() - want) < 1f) {
                        id = m.getModeId();
                    }
                }
                if (id != 0) {
                    android.view.WindowManager.LayoutParams lp = getWindow().getAttributes();
                    if (lp.preferredDisplayModeId != id) {
                        lp.preferredDisplayModeId = id;
                        getWindow().setAttributes(lp);
                        Log.i(TAG, "fps: preferredDisplayModeId " + id + " (" + want + " Hz)");
                    }
                } else {
                    Log.i(TAG, "fps: no display mode of " + want + " Hz");
                }
            }
        } catch (RuntimeException e) {
            Log.w(TAG, "fps: request failed: " + e);
        }
    }

    /** Pads the surface's parent by the cutout and the rounded corners (system bars are hidden, so they take nothing). */
    private static void applySafeArea(View v, WindowInsets insets) {
        int l = 0, t = 0, r = 0, b = 0;
        if (Build.VERSION.SDK_INT >= 28) {
            DisplayCutout c = insets.getDisplayCutout();
            if (c != null) {
                l = c.getSafeInsetLeft();
                t = c.getSafeInsetTop();
                r = c.getSafeInsetRight();
                b = c.getSafeInsetBottom();
            }
        }
        if (Build.VERSION.SDK_INT >= 31) {
            // a corner of radius R cuts a square UI corner by about R(1 - 1/sqrt 2): keep that much off each edge
            int[] pos = { RoundedCorner.POSITION_TOP_LEFT, RoundedCorner.POSITION_TOP_RIGHT,
                          RoundedCorner.POSITION_BOTTOM_RIGHT, RoundedCorner.POSITION_BOTTOM_LEFT };
            int[] rad = new int[4];
            for (int i = 0; i < 4; i++) {
                RoundedCorner rc = insets.getRoundedCorner(pos[i]);
                rad[i] = rc != null ? (int) Math.ceil(rc.getRadius() * 0.30) : 0;
            }
            l = Math.max(l, Math.max(rad[0], rad[3]));
            r = Math.max(r, Math.max(rad[1], rad[2]));
            t = Math.max(t, Math.max(rad[0], rad[1]));
            b = Math.max(b, Math.max(rad[2], rad[3]));
        }
        if (v.getPaddingLeft() != l || v.getPaddingTop() != t || v.getPaddingRight() != r || v.getPaddingBottom() != b) {
            Log.i(TAG, "safe area padding l=" + l + " t=" + t + " r=" + r + " b=" + b);
            v.setPadding(l, t, r, b);
        }
    }

    /** Immersive: bars hidden, shown for a moment by a swipe from the edge. SDL's own window style does the same with the
     *  pre-API-30 flags; this one runs after it (posted) and again on every focus gain. */
    private void hideSystemBars() {
        final Window w = getWindow();
        w.getDecorView().post(new Runnable() {
            @Override
            public void run() {
                if (Build.VERSION.SDK_INT >= 30) {
                    w.setDecorFitsSystemWindows(false);
                    WindowInsetsController c = w.getInsetsController();
                    if (c != null) {
                        c.hide(WindowInsets.Type.systemBars());
                        c.setSystemBarsBehavior(WindowInsetsController.BEHAVIOR_SHOW_TRANSIENT_BARS_BY_SWIPE);
                    }
                } else {
                    w.getDecorView().setSystemUiVisibility(View.SYSTEM_UI_FLAG_FULLSCREEN | View.SYSTEM_UI_FLAG_HIDE_NAVIGATION
                            | View.SYSTEM_UI_FLAG_IMMERSIVE_STICKY | View.SYSTEM_UI_FLAG_LAYOUT_FULLSCREEN
                            | View.SYSTEM_UI_FLAG_LAYOUT_HIDE_NAVIGATION | View.SYSTEM_UI_FLAG_LAYOUT_STABLE);
                }
            }
        });
    }

    @Override
    public void onWindowFocusChanged(boolean hasFocus) {
        super.onWindowFocusChanged(hasFocus);
        if (hasFocus) hideSystemBars();
    }

    // ---- AND-11: the background (docs/v35/AND-11.md) ----------------------------------------------------------------------------
    /** the app was hidden (true) or is on screen again (false): the UI's background policy, the pending save, the session marker */
    private static native void nativeAppBackground(boolean background, String filesDir);

    private boolean netStopped;

    private void reportBackground(boolean bg) {
        try {
            nativeAppBackground(bg, getFilesDir().getAbsolutePath());
        } catch (UnsatisfiedLinkError e) {
            Log.w(TAG, "lifecycle: native side not ready: " + e);
        }
    }

    // onStop / onStart: where SDL itself pauses and resumes its native side on API 24+ (multi-window systems). A phone call, the
    // lock screen, HOME and the app switcher all end here; the notification shade or a dialog over the app does not.
    @Override
    protected void onStop() {
        Log.i(TAG, "lifecycle: onStop (the app is hidden)");
        reportBackground(true);
        // AND8-4: no radio lock in the background; the polling stops until the app is seen again
        netHandler.removeCallbacks(netPoll);
        applyNet(0);
        netStopped = true;
        voiceHandler.removeCallbacks(voicePoll);   // AND-10: the card's answers are read while the app is on screen
        super.onStop();
    }

    @Override
    protected void onStart() {
        super.onStart();
        Log.i(TAG, "lifecycle: onStart (the app is on screen)");
        reportBackground(false);
        voiceHandler.removeCallbacks(voicePoll);
        voiceHandler.postDelayed(voicePoll, VOICE_POLL_MS);
        reportRoute();
        reportHardwareKeyboard();   // 3.7 Y-CILA: a keyboard plugged in or out while the app was away
        if (netStopped) {
            netStopped = false;
            netHandler.removeCallbacks(netPoll);
            netHandler.postDelayed(netPoll, NET_POLL_MS);
        }
    }

    @Override
    public void onConfigurationChanged(android.content.res.Configuration c) {
        super.onConfigurationChanged(c);   // configChanges (manifest): a rotation keeps this activity and its native side
        reportHardwareKeyboard();   // 3.7 Y-CILA: a keyboard change arrives here too (configChanges keyboard|keyboardHidden)
        Log.i(TAG, "lifecycle: configuration changed in place (orientation " + c.orientation + ", " + c.screenWidthDp + "x" + c.screenHeightDp + " dp)");
    }

    @Override
    protected void onNewIntent(Intent intent) {
        super.onNewIntent(intent);
        handleTestIntent(intent);
    }

    @Override
    protected void onDestroy() {
        final boolean finishing = isFinishing();
        stopNet();   // AND-8: no lock outlives the activity
        stopVoice();   // AND-10
        unwatchHardwareKeyboard();   // 3.7 Y-CILA
        super.onDestroy();
        if (finishing) {
            // the native side (SDL_main) has returned: end the process, so the next start loads libmain.so afresh
            Log.i(TAG, "activity finished: process exit");
            System.exit(0);
        }
    }

    // ---- TEST builds: a Java exception raised from a fault signal while the JIT runs ----------------------------------------
    private static volatile int sDepth;

    private static int touch(int[] a) {
        return a[0];   // an implicit null check in compiled code: a null `a` faults (SIGSEGV), ART turns it into an NPE
    }

    private static int recurse(int n) {
        sDepth = n;
        return recurse(n + 1) + 1;   // the stack guard page faults: ART turns it into a StackOverflowError
    }

    private android.view.inputmethod.InputConnection testInput;

    private static String decodeHex(String hex) throws java.io.UnsupportedEncodingException {
        if (hex == null) return null;
        byte[] b = new byte[hex.length() / 2];
        for (int i = 0; i < b.length; i++) b[i] = (byte) Integer.parseInt(hex.substring(2 * i, 2 * i + 2), 16);
        return new String(b, "UTF-8");
    }

    /**
     * AND-12, the TEST app only ({@link TestGate}): the variables the desktop automation reads (BLT2_APP_DEBUG_PORT,
     * BLT2_RUNNER_DEBUG_PORT, BLT2_RUNNER_ENV, BLT2_AUTO_*, NDS_*, SDL_*) come as string extras of the start command:
     * {@code am start -n <pkg>/com.octoblast.app.OctoblastActivity -e BLT2_APP_DEBUG_PORT 29811 -e BLT2_LOBBY_PORT 26795}.
     * They are put into the process environment (android.system.Os.setenv) before the native side starts. Only on a cold
     * start (a second {@code am start} of a running app does not reach onCreate again: force-stop first). The live app never
     * gets here: the gate is closed, and the native side clears the same names in a live build.
     */
    private void applyTestEnv(Intent intent) {
        if (intent == null || intent.getExtras() == null || !TestGate.open(this)) return;
        Bundle ex = intent.getExtras();
        int n = 0;
        for (String k : ex.keySet()) {
            if (!k.matches("(BLT2|NDS|SDL)_[A-Z0-9_]+")) continue;   // ours and SDL's only
            Object v = ex.get(k);
            if (v == null) continue;
            try {
                android.system.Os.setenv(k, String.valueOf(v), true);
                Log.i(TAG, "test: env " + k + " set from the start command");
                n++;
            } catch (android.system.ErrnoException e) {
                Log.e(TAG, "test: env " + k + " failed: " + e);
            }
        }
        Log.i(TAG, "test: " + n + " environment entries from the start command");
    }

    private void handleTestIntent(Intent intent) {
        if (intent == null || !TestGate.open(this)) return;
        // TEST builds, opt-in per start from adb (--ez octoblast_show_when_locked true): this activity alone is shown over
        // a locked phone, so the test tools can drive it without anybody unlocking the phone; the lock itself is untouched
        // (HOME or the power key lands on the lock screen as always)
        if (intent.getBooleanExtra("octoblast_show_when_locked", false) && Build.VERSION.SDK_INT >= 27) {
            setShowWhenLocked(true);
            setTurnScreenOn(true);
            Log.i(TAG, "test: shown over the lock screen (TEST build, adb opt-in)");
        }
        String fps = intent.getStringExtra("octoblast_fps");
        if (fps != null) {
            sFpsMode = fps;
            Log.i(TAG, "test: display rate request '" + fps + "'");
            requestFrameRate();
        }
        // TEST builds (AND-KB): what a system keyboard does, without a keyboard. The calls go to SDL's own input connection (the object a
        // real keyboard talks to: SDLInputConnection, which turns them into SDL_TEXTINPUT and backspace key events), so the path is the
        // real one from there on. The UTF-8 bytes come as hex (adb's shell quoting cannot carry ç ğ ı İ ö ş ü):
        //   octoblast_text_hex = commitText, octoblast_compose_hex = setComposingText (the word the keyboard is still working on),
        //   octoblast_delete = deleteSurroundingText(n, 0) (the keyboard's backspace, n UTF-16 units).
        if (intent.hasExtra("octoblast_text_hex") || intent.hasExtra("octoblast_compose_hex") || intent.hasExtra("octoblast_delete")) {
            try {
                final View te = mTextEdit;   // SDL's DummyEdit (its class is package-private: used as a View)
                if (testInput == null && te != null) testInput = te.onCreateInputConnection(new android.view.inputmethod.EditorInfo());
                String ch = decodeHex(intent.getStringExtra("octoblast_compose_hex"));
                String tx = decodeHex(intent.getStringExtra("octoblast_text_hex"));
                int del = intent.getIntExtra("octoblast_delete", 0);
                intent.removeExtra("octoblast_compose_hex");
                intent.removeExtra("octoblast_text_hex");
                intent.removeExtra("octoblast_delete");
                if (testInput == null) {
                    Log.e(TAG, "test: no SDL input connection");
                } else {
                    if (ch != null) testInput.setComposingText(ch, 1);
                    if (tx != null) testInput.commitText(tx, 1);
                    if (del > 0) testInput.deleteSurroundingText(del, 0);
                    Log.i(TAG, "test: input connection: composing " + (ch == null ? 0 : ch.length()) + ", committed " + (tx == null ? 0 : tx.length())
                            + ", deleted " + del + " UTF-16 units");
                }
            } catch (Exception e) {
                Log.e(TAG, "test: text injection failed: " + e);
            }
        }
        // TEST builds: the picker's answer without the picker (the system's picker is another app's UI and the phone may be
        // locked): the names of files under files/test_pick_src/, served by TestPickProvider as content:// URIs, go the same
        // way as a real answer: SetupFiles.stage -> dropped files -> the Kurulum
        String pick = intent.getStringExtra("octoblast_test_pick");
        if (pick != null) {
            intent.removeExtra("octoblast_test_pick");
            List<Uri> uris = new ArrayList<Uri>();
            for (String n : pick.split(",")) {
                if (!n.isEmpty()) uris.add(Uri.parse("content://" + getPackageName() + ".testpick/f/" + Uri.encode(n)));
            }
            Log.i(TAG, "test: " + uris.size() + " picked files without the picker");
            deliverSetupFiles(uris);
        }
        // TEST builds (AND-9): what HOME does to this app, without a system key event: the task goes behind the others
        // (--ez octoblast_test_background true); an `am start` of this activity brings it back
        if (intent.getBooleanExtra("octoblast_test_background", false)) {
            intent.removeExtra("octoblast_test_background");
            final boolean moved = moveTaskToBack(true);
            Log.i(TAG, "test: task moved to the background: " + moved);
        }
        // TEST builds (AND-11): a rotation without touching the phone's settings: this activity asks for landscape / portrait
        // (--es octoblast_test_orientation land|port|user; "user" is the manifest's fullUser again). The system rotates the app, the
        // activity stays (configChanges) and onConfigurationChanged logs it
        String orient = intent.getStringExtra("octoblast_test_orientation");
        if (orient != null) {
            intent.removeExtra("octoblast_test_orientation");
            int o = "land".equals(orient) ? android.content.pm.ActivityInfo.SCREEN_ORIENTATION_SENSOR_LANDSCAPE
                    : "port".equals(orient) ? android.content.pm.ActivityInfo.SCREEN_ORIENTATION_SENSOR_PORTRAIT
                    : android.content.pm.ActivityInfo.SCREEN_ORIENTATION_FULL_USER;
            setRequestedOrientation(o);
            Log.i(TAG, "test: requested orientation " + orient);
        }
        final String what = intent.getStringExtra("octoblast_test");
        if (what == null) return;
        intent.removeExtra("octoblast_test");
        Thread t = new Thread(new Runnable() {
            @Override
            public void run() {
                runTest(what);
            }
        }, "octoblast-test");
        t.start();
        try {
            t.join(30000);
        } catch (InterruptedException e) {
            Thread.currentThread().interrupt();
        }
        runTest(what);   // and once on the UI thread itself
    }

    private static void runTest(String what) {
        final String th = Thread.currentThread().getName();
        if ("npe".equals(what)) {
            int[] ok = new int[] { 1 };
            int sum = 0;
            for (int i = 0; i < 400000; i++) sum += touch(ok);   // warm up: ART compiles touch()
            int caught = 0;
            for (int i = 0; i < 1000; i++) {
                try {
                    sum += touch(null);
                } catch (NullPointerException e) {
                    caught++;
                }
            }
            Log.i(TAG, "test npe on " + th + ": " + caught + " of 1000 NullPointerException caught (sum " + sum + ")");
        } else if ("stack".equals(what)) {
            int caught = 0;
            for (int i = 0; i < 20; i++) {
                try {
                    recurse(0);
                } catch (StackOverflowError e) {
                    caught++;
                }
            }
            Log.i(TAG, "test stack on " + th + ": " + caught + " of 20 StackOverflowError caught (last depth " + sDepth + ")");
        } else {
            Log.i(TAG, "test " + what + ": unknown (npe | stack)");
        }
    }
}
