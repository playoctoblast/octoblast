package com.octoblast.app;

import android.Manifest;
import android.app.Activity;
import android.content.ContentResolver;
import android.content.ContentUris;
import android.content.ContentValues;
import android.content.Context;
import android.content.pm.PackageManager;
import android.database.Cursor;
import android.media.MediaScannerConnection;
import android.net.Uri;
import android.os.Build;
import android.os.Bundle;
import android.os.Environment;
import android.os.ParcelFileDescriptor;
import android.os.StatFs;
import android.provider.MediaStore;
import android.util.Log;

import java.io.File;
import java.io.FileInputStream;
import java.io.FileOutputStream;
import java.io.IOException;
import java.util.HashSet;
import java.util.Locale;
import java.util.Set;
import java.util.concurrent.CountDownLatch;
import java.util.concurrent.TimeUnit;

/**
 * [3.7 P-GALERI] (docs/v37/P-GALERI.md, ruling 435): the finished videos of the app are in the phone's gallery, Movies/Octoblast (TEST channel:
 * Movies/Octoblast TEST), never in a folder the player cannot open; the app deletes none of them.
 * <ul>
 * <li>Android 10 and later: an entry of the system's media store that nobody else sees (IS_PENDING) while it is written through its file
 * descriptor, shown when the video is whole. No permission.</li>
 * <li>Android 8 and 9: the file Movies/Octoblast/&lt;name&gt;.part.mp4, renamed and scanned when it is whole. Needs the storage permission
 * (WRITE_EXTERNAL_STORAGE, maxSdkVersion 28), asked when a video is made.</li>
 * <li>What is being written is remembered in the app's own settings, so the next start removes what a killed app left half made
 * ({@link VideoBook}: only an entry that is still unfinished and ours).</li>
 * <li>The videos older builds kept in files/clips move here once ({@link #tidy}); an old file goes only after its copy is in the gallery.
 * Android 8 and 9 ask for the permission when the player opens Tekrarlar with such videos waiting, once ({@link #opened}).</li>
 * </ul>
 * The native side is android/src/android_gallery.cpp. create / publish / discard run on the video job's thread, the rest on SDL's.
 * Strings go over JNI as "a\nb\nc"; "!text" is an error.
 */
final class Gallery {
    static final int REQ_STORAGE = 7711;
    private static final String TAG = "octoblast";
    private static final String PREFS = "octoblast_gallery";
    private static final long KEEP_FREE = 100L * 1000 * 1000;
    private static final boolean STORE = Build.VERSION.SDK_INT >= 29;
    private static final Object LOCK = new Object();

    private static volatile boolean asking, refused, moving;
    private static int moved;
    private static long shortBy;        // [3.7 P-CILA4] (GAL-6) bytes the biggest waiting older video still needs
    private static boolean shortSaid;   // once in a run of the app
    private static String oldFolder;

    private Gallery() {
    }

    // ---- the permission (Android 8 / 9 only) ------------------------------------------------------------------------------------
    /** 0 granted, 1 to be asked or not answered yet, 2 refused */
    static int access(Context c) {
        if (STORE || c.checkSelfPermission(Manifest.permission.WRITE_EXTERNAL_STORAGE) == PackageManager.PERMISSION_GRANTED) return 0;
        return refused && !asking ? 2 : 1;
    }

    static void ask(final Activity a) {
        if (STORE) return;
        asking = true;
        a.runOnUiThread(new Runnable() {
            @Override
            public void run() {
                Log.i(TAG, "gallery: asking WRITE_EXTERNAL_STORAGE (system dialog)");
                a.requestPermissions(new String[] { Manifest.permission.WRITE_EXTERNAL_STORAGE }, REQ_STORAGE);
            }
        });
    }

    static void answered(Context c, int[] grants) {
        final boolean ok = grants != null && grants.length > 0 && grants[0] == PackageManager.PERMISSION_GRANTED;
        Log.i(TAG, "gallery: WRITE_EXTERNAL_STORAGE " + (ok ? "granted" : "denied"));
        refused = !ok;
        asking = false;
        if (ok && oldFolder != null) moveOld(c, oldFolder);
    }

    /** Tekrarlar was opened */
    static void opened(Activity a) {
        if (oldFolder == null || asking) return;
        if (!STORE && book(a.getApplicationContext()).askNow(access(a) == 0, new File(oldFolder))) ask(a);
        else if (access(a) == 0) moveOld(a.getApplicationContext(), oldFolder);   // [3.7 P-CILA4] the ones that found no space at the start
    }

    // ---- the folder --------------------------------------------------------------------------------------------------------------
    private static String album(Context c) {
        String channel = "test";
        try {
            Bundle md = c.getPackageManager().getApplicationInfo(c.getPackageName(), PackageManager.GET_META_DATA).metaData;
            if (md != null) channel = md.getString("octoblast.channel", channel);
        } catch (PackageManager.NameNotFoundException e) {
            // our own package: cannot happen
        }
        return "live".equals(channel) ? "Octoblast" : "Octoblast " + channel.toUpperCase(Locale.ROOT);   // [3.7 S-PAKET] the live dex does not name the TEST album
    }

    private static File legacyDir(Context c) {
        return new File(Environment.getExternalStoragePublicDirectory(Environment.DIRECTORY_MOVIES), album(c));
    }

    static String spaceDir() {
        return Environment.getExternalStorageDirectory().getAbsolutePath();
    }

    // ---- what is being written, kept over a kill --------------------------------------------------------------------------------
    private static VideoBook book;

    private static synchronized VideoBook book(Context c) {
        if (book == null) book = new VideoBook(new Phone(c.getApplicationContext()));
        return book;
    }

    private static void remember(Context c, String id, boolean on) {
        book(c).writing(id, on);
    }

    /** what {@link VideoBook} needs of the phone */
    private static final class Phone implements VideoBook.Store {
        private final Context c;

        Phone(Context c) {
            this.c = c;
        }

        @Override
        public Set<String> load(String key) {
            return new HashSet<String>(c.getSharedPreferences(PREFS, Context.MODE_PRIVATE).getStringSet(key, new HashSet<String>()));
        }

        @Override
        public void save(String key, Set<String> v) {
            c.getSharedPreferences(PREFS, Context.MODE_PRIVATE).edit().putStringSet(key, v).commit();
        }

        @Override
        public VideoBook.State state(String id) {
            return Gallery.state(c, id);
        }

        @Override
        public boolean remove(String id) {
            try {
                if (!STORE) return new File(id).delete();
                return c.getContentResolver().delete(Uri.parse(id), null, null) > 0;
            } catch (RuntimeException e) {
                Log.w(TAG, "gallery: an unfinished entry could not be removed: " + e);
                return false;
            }
        }

        @Override
        public String copy(File f) {
            return Gallery.copy(c, f);
        }

        @Override
        public boolean show(String id) {
            return !publish(c, id).startsWith("!");
        }

        @Override
        public boolean delete(File f) {
            return f.delete() || !f.exists();
        }
    }

    private static VideoBook.State state(Context c, String id) {
        if (!STORE) {   // the half file's path
            if (!id.endsWith(".part.mp4")) return VideoBook.State.FOREIGN;
            if (access(c) != 0) return VideoBook.State.UNKNOWN;
            if (new File(id).exists()) return VideoBook.State.WRITING;
            return new File(id.substring(0, id.length() - ".part.mp4".length()) + ".mp4").exists() ? VideoBook.State.SHOWN : VideoBook.State.GONE;
        }
        final String[] cols = { MediaStore.MediaColumns.IS_PENDING, MediaStore.MediaColumns.OWNER_PACKAGE_NAME };
        Cursor q = null;
        try {
            if (Build.VERSION.SDK_INT >= 30) {
                Bundle all = new Bundle();
                all.putInt(MediaStore.QUERY_ARG_MATCH_PENDING, MediaStore.MATCH_INCLUDE);
                q = c.getContentResolver().query(Uri.parse(id), cols, all, null);
            } else {
                q = c.getContentResolver().query(MediaStore.setIncludePending(Uri.parse(id)), cols, null, null, null);
            }
            if (q == null) return VideoBook.State.UNKNOWN;
            if (!q.moveToFirst()) return VideoBook.State.GONE;
            if (!c.getPackageName().equals(q.getString(1))) return VideoBook.State.FOREIGN;
            return q.getInt(0) == 1 ? VideoBook.State.WRITING : VideoBook.State.SHOWN;
        } catch (RuntimeException e) {
            Log.w(TAG, "gallery: an entry could not be read: " + e);
            return VideoBook.State.UNKNOWN;
        } finally {
            if (q != null) q.close();
        }
    }

    // ---- one video --------------------------------------------------------------------------------------------------------------
    /** "fd\nid\nname"; the caller owns the descriptor */
    static String create(Context c, String name) {
        String id = null;
        try {
            ParcelFileDescriptor fd;
            if (STORE) {
                ContentValues v = new ContentValues();
                v.put(MediaStore.MediaColumns.DISPLAY_NAME, name);
                v.put(MediaStore.MediaColumns.MIME_TYPE, "video/mp4");
                v.put(MediaStore.MediaColumns.RELATIVE_PATH, Environment.DIRECTORY_MOVIES + "/" + album(c));
                v.put(MediaStore.MediaColumns.IS_PENDING, 1);
                Uri u = c.getContentResolver().insert(MediaStore.Video.Media.getContentUri(MediaStore.VOLUME_EXTERNAL_PRIMARY), v);
                if (u == null) return "!the gallery gave no entry";
                id = u.toString();
                remember(c, id, true);
                fd = c.getContentResolver().openFileDescriptor(u, "rw");
            } else {
                File d = legacyDir(c);
                if (!d.isDirectory() && !d.mkdirs()) return "!cannot make " + d.getName();
                String stem = name.endsWith(".mp4") ? name.substring(0, name.length() - 4) : name;
                String s = stem;
                for (int k = 2; new File(d, s + ".mp4").exists() || new File(d, s + ".part.mp4").exists(); k++) s = stem + "-" + k;
                name = s + ".mp4";
                File f = new File(d, s + ".part.mp4");
                id = f.getAbsolutePath();
                remember(c, id, true);
                fd = ParcelFileDescriptor.open(f, ParcelFileDescriptor.MODE_READ_WRITE | ParcelFileDescriptor.MODE_CREATE | ParcelFileDescriptor.MODE_TRUNCATE);
            }
            if (fd == null) throw new IOException("no descriptor");
            Log.i(TAG, "gallery: entry open (" + (STORE ? "media store" : "file") + ")");
            return fd.detachFd() + "\n" + id + "\n" + name;
        } catch (Exception e) {
            if (id != null) discard(c, id);
            return "!" + e;
        }
    }

    /** the video is whole: "id\nname", the content address other apps can be given */
    static String publish(Context c, String id) {
        try {
            if (STORE) {
                Uri u = Uri.parse(id);
                ContentValues v = new ContentValues();
                v.put(MediaStore.MediaColumns.IS_PENDING, 0);
                if (c.getContentResolver().update(u, v, null, null) != 1) return "!the gallery did not take the video";
                remember(c, id, false);   // killed before this: the next start sees a finished entry and only forgets it
                String name = nameOf(c, u);
                Log.i(TAG, "gallery: published");
                return id + "\n" + (name == null ? "" : name);
            }
            File part = new File(id);
            String n = part.getName();
            File f = new File(part.getParentFile(), n.substring(0, n.length() - ".part.mp4".length()) + ".mp4");
            if (f.exists() || !part.renameTo(f)) return "!the finished video could not be renamed";
            remember(c, id, false);
            Uri u = null;
            try {
                u = scan(c, f);
            } catch (Exception e) {
                Log.w(TAG, "gallery: the scan was stopped: " + e);
            }
            // null: the file is there, other apps' next scan finds it; only sharing needs the address
            Log.i(TAG, "gallery: published (" + (u == null ? "not scanned" : "scanned") + ")");
            return (u == null ? f.getAbsolutePath() : u.toString()) + "\n" + f.getName();
        } catch (Exception e) {
            return "!" + e;
        }
    }

    /** an entry that was never published */
    static void discard(Context c, String id) {
        Log.i(TAG, "gallery: unfinished entry " + (book(c).discard(id) ? "done with" : "kept for the next start"));
    }

    private static String nameOf(Context c, Uri u) {
        try (Cursor q = c.getContentResolver().query(u, new String[] { MediaStore.MediaColumns.DISPLAY_NAME }, null, null, null)) {
            return q != null && q.moveToFirst() ? q.getString(0) : null;
        } catch (RuntimeException e) {   // the video is there all the same
            return null;
        }
    }

    private static Uri scan(Context c, File f) throws InterruptedException {
        final Uri[] out = new Uri[1];
        final CountDownLatch done = new CountDownLatch(1);
        MediaScannerConnection.scanFile(c.getApplicationContext(), new String[] { f.getAbsolutePath() }, new String[] { "video/mp4" },
                new MediaScannerConnection.OnScanCompletedListener() {
                    @Override
                    public void onScanCompleted(String path, Uri uri) {
                        out[0] = uri;
                        done.countDown();
                    }
                });
        done.await(10, TimeUnit.SECONDS);
        return out[0];
    }

    /** a video of ours that can still be read: the address for the share sheet */
    static Uri shareable(Context c, String id) {
        Uri u = Uri.parse(id);
        if (!ContentResolver.SCHEME_CONTENT.equals(u.getScheme()) || !MediaStore.AUTHORITY.equals(u.getAuthority())) return null;
        try {
            ContentUris.parseId(u);
            ParcelFileDescriptor p = c.getContentResolver().openFileDescriptor(u, "r");
            if (p == null) return null;
            p.close();
            return u;
        } catch (Exception e) {   // deleted in the gallery meanwhile
            Log.w(TAG, "gallery: the video cannot be shared: " + e);
            return null;
        }
    }

    // ---- the app's start --------------------------------------------------------------------------------------------------------
    static void tidy(final Context c, final String clips) {
        final Set<String> left = new Phone(c).load(VideoBook.PENDING);
        oldFolder = clips;
        new Thread(new Runnable() {
            @Override
            public void run() {
                for (String id : left) discard(c, id);
                if (access(c) == 0) moveOld(c, clips);
            }
        }, "gallery-tidy").start();
    }

    static int takeMoved() {
        synchronized (LOCK) {
            if (moving) return 0;   // one message when all are there
            int n = moved;
            moved = 0;
            return n;
        }
    }

    /** [3.7 P-CILA4] how much space the older videos that could not move still need; 0 = none, or said already */
    static long takeShort() {
        synchronized (LOCK) {
            if (moving || shortBy <= 0 || shortSaid) return 0;
            shortSaid = true;
            return shortBy;
        }
    }

    private static void moveOld(final Context c, final String clips) {
        synchronized (LOCK) {
            if (moving) return;
            moving = true;
        }
        new Thread(new Runnable() {
            @Override
            public void run() {
                try {
                    File[] all = new File(clips).listFiles();
                    if (all == null) return;
                    synchronized (LOCK) {
                        shortBy = 0;
                    }
                    for (File f : all) {
                        if (!VideoBook.finished(f)) continue;
                        final long missing = f.length() + KEEP_FREE - new StatFs(spaceDir()).getAvailableBytes();
                        boolean ok = book(c).move(f, missing < 0);
                        if (missing >= 0 && f.exists()) {
                            synchronized (LOCK) {
                                shortBy = Math.max(shortBy, missing + 1);
                            }
                        }
                        Log.i(TAG, "gallery: an older video " + (ok ? "is in the gallery" : "did not move now") + (f.exists() ? ", its old file is still there" : ""));
                        if (ok) {
                            synchronized (LOCK) {
                                moved++;
                            }
                        }
                    }
                } catch (RuntimeException e) {
                    Log.w(TAG, "gallery: older videos: " + e);
                } finally {
                    moving = false;
                }
            }
        }, "gallery-move").start();
    }

    /** every byte of `f` in a new unfinished entry: its id, or null and nothing stays */
    private static String copy(Context c, File f) {
        String[] e = create(c, f.getName()).split("\n");
        if (e.length != 3) {
            Log.w(TAG, "gallery: " + e[0]);
            return null;
        }
        long n = 0;
        try (ParcelFileDescriptor fd = ParcelFileDescriptor.adoptFd(Integer.parseInt(e[0]));
             FileInputStream in = new FileInputStream(f);
             FileOutputStream out = new FileOutputStream(fd.getFileDescriptor())) {
            byte[] b = new byte[1 << 18];
            for (int k; (k = in.read(b)) > 0; n += k) out.write(b, 0, k);
            out.getFD().sync();
        } catch (IOException x) {
            Log.w(TAG, "gallery: copying an older video: " + x);
            n = -1;
        }
        if (n == f.length()) return e[1];
        discard(c, e[1]);
        return null;
    }
}
