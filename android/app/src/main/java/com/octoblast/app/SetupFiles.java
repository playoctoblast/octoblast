package com.octoblast.app;

import android.content.ContentResolver;
import android.content.Context;
import android.database.Cursor;
import android.net.Uri;
import android.provider.OpenableColumns;
import android.util.Log;

import org.json.JSONObject;

import java.io.File;
import java.io.FileInputStream;
import java.io.FileOutputStream;
import java.io.IOException;
import java.io.InputStream;
import java.io.RandomAccessFile;
import java.util.ArrayList;
import java.util.HashSet;
import java.util.List;
import java.util.Set;

/**
 * AND-7: the file the player picked for Kurulum (the game file; E-FREEBIOS: no BIOS any more), copied from the system picker's
 * content URIs into the app's own private folder {@code files/setup/}. Nothing is judged here: the copies are handed to the
 * app's shared Kurulum code (app/setup.cpp: by content, the same cards as on the desktop) as dropped files. No storage
 * permission is needed (Storage Access Framework: the picker grants read access to exactly the files the player chose).
 *
 * <p>A copy is written to a temporary name and renamed into place, so a failed or cancelled copy never leaves half a file under a
 * real name. Copies the app no longer refers to (the settings name the accepted game file) are removed at the next pick,
 * except the previous pick's (a wrong file can still be on show on its row). A file bigger than the largest DS card
 * (kRomMaxSize, 512 MiB: a DSi NAND dump, a movie) is not copied: a sparse placeholder of the same size with only its first
 * bytes keeps the right card ("too big") without using the phone's storage.
 */
final class SetupFiles {
    private static final String TAG = "octoblast";
    /** app/app_api.h kRomMaxSize: above it the Kurulum refuses a file without reading it */
    static final long COPY_MAX = 512L << 20;
    private static final int HEAD = 1 << 20;

    /** the previous pick's copies (still possibly on show on a row) */
    private static final Set<String> sLast = new HashSet<String>();

    private SetupFiles() {}

    /** At every start: the copies the settings do not name (a wrong file that was on show when the app ended) are removed. */
    static synchronized void pruneAtStart(Context ctx) {
        File dir = new File(ctx.getFilesDir(), "setup");
        if (dir.isDirectory()) prune(dir, referenced(ctx));
    }

    /** Copies every URI; returns the absolute paths of the copies, in the order given (a failed one is left out). */
    static synchronized List<String> stage(Context ctx, List<Uri> uris) {
        File dir = new File(ctx.getFilesDir(), "setup");
        if (!dir.isDirectory() && !dir.mkdirs()) {
            Log.e(TAG, "setup: cannot create " + dir);
            return new ArrayList<String>();
        }
        Set<String> keep = referenced(ctx);
        prune(dir, keep);
        Set<String> now = new HashSet<String>();
        List<String> out = new ArrayList<String>();
        for (Uri u : uris) {
            try {
                File f = copyOne(ctx.getContentResolver(), u, dir, keep, now);
                if (f != null) {
                    out.add(f.getAbsolutePath());
                    now.add(f.getAbsolutePath());
                }
            } catch (IOException | RuntimeException e) {
                Log.e(TAG, "setup: copy of one picked file failed: " + e);
            }
        }
        sLast.clear();
        sLast.addAll(now);
        return out;
    }

    private static File copyOne(ContentResolver cr, Uri u, File dir, Set<String> keep, Set<String> now) throws IOException {
        String name = null;
        long size = -1;
        try (Cursor c = cr.query(u, new String[] { OpenableColumns.DISPLAY_NAME, OpenableColumns.SIZE }, null, null, null)) {
            if (c != null && c.moveToFirst()) {
                int i = c.getColumnIndex(OpenableColumns.DISPLAY_NAME);
                if (i >= 0 && !c.isNull(i)) name = c.getString(i);
                int j = c.getColumnIndex(OpenableColumns.SIZE);
                if (j >= 0 && !c.isNull(j)) size = c.getLong(j);
            }
        } catch (RuntimeException e) {
            Log.w(TAG, "setup: no name / size from the provider: " + e);
        }
        if (name == null || name.isEmpty()) name = u.getLastPathSegment();
        File dst = target(dir, safeName(name), keep, now);
        File tmp = new File(dir, ".tmp-" + System.nanoTime());
        try (InputStream in = cr.openInputStream(u)) {
            if (in == null) throw new IOException("no stream");
            if (size > COPY_MAX) {
                // too big for a DS card: the head only, the length as the real one (sparse); the Kurulum says "too big"
                byte[] b = new byte[HEAD];
                int n = in.read(b);
                try (RandomAccessFile r = new RandomAccessFile(tmp, "rw")) {
                    if (n > 0) r.write(b, 0, n);
                    r.setLength(size);
                }
            } else {
                byte[] b = new byte[1 << 20];
                long total = 0;
                try (FileOutputStream o = new FileOutputStream(tmp)) {
                    int n;
                    while ((n = in.read(b)) > 0) {
                        total += n;
                        if (total > COPY_MAX) throw new IOException("bigger than announced");
                        o.write(b, 0, n);
                    }
                    o.getFD().sync();
                }
            }
        } catch (IOException | RuntimeException e) {
            //noinspection ResultOfMethodCallIgnored
            tmp.delete();
            throw e;
        }
        if (!tmp.renameTo(dst)) {
            //noinspection ResultOfMethodCallIgnored
            tmp.delete();
            throw new IOException("rename failed");
        }
        Log.i(TAG, "setup: copied " + dst.length() + " bytes to setup/" + dst.getName());
        return dst;
    }

    /** the file name for a copy: the picked name's safe form; a name that holds a file the app still uses gets "-2", "-3" ... */
    private static File target(File dir, String name, Set<String> keep, Set<String> now) {
        String base = name, ext = "";
        int dot = name.lastIndexOf('.');
        if (dot > 0) {
            base = name.substring(0, dot);
            ext = name.substring(dot);
        }
        for (int k = 1; k < 1000; k++) {
            File f = new File(dir, k == 1 ? name : base + "-" + k + ext);
            String p = f.getAbsolutePath();
            if (!keep.contains(p) && !now.contains(p) && !sLast.contains(p)) return f;
        }
        return new File(dir, "pick-" + System.nanoTime());
    }

    /** letters, digits, dot, dash, underscore only; never a leading dot; at most 64 characters (the picked name's tail kept) */
    static String safeName(String n) {
        StringBuilder b = new StringBuilder();
        for (int i = 0; i < n.length(); i++) {
            char c = n.charAt(i);
            boolean ok = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '.' || c == '-' || c == '_';
            b.append(ok ? c : '_');
        }
        String s = b.toString();
        if (s.length() > 64) s = s.substring(s.length() - 64);
        while (s.startsWith(".")) s = s.substring(1);
        return s.isEmpty() ? "file" : s;
    }

    /** the path the settings remember (rom_path): the accepted file. E-FREEBIOS: a 3.5 copy of bios7/bios9 is no longer
     *  referenced, so the next pick removes it */
    private static Set<String> referenced(Context ctx) {
        Set<String> r = new HashSet<String>();
        File f = new File(ctx.getFilesDir(), "launcher_settings.json");
        if (!f.isFile() || f.length() > (1 << 20)) return r;
        try (FileInputStream in = new FileInputStream(f)) {
            byte[] b = new byte[(int) f.length()];
            int off = 0;
            while (off < b.length) {
                int n = in.read(b, off, b.length - off);
                if (n <= 0) break;
                off += n;
            }
            JSONObject o = new JSONObject(new String(b, 0, off, "UTF-8"));
            for (String k : new String[] { "rom_path" }) {
                String p = o.optString(k, "");
                if (!p.isEmpty()) r.add(new File(p).getAbsolutePath());
            }
        } catch (Exception e) {
            Log.w(TAG, "setup: settings not readable, keeping every copy: " + e);
            File[] all = new File(ctx.getFilesDir(), "setup").listFiles();
            if (all != null) for (File x : all) r.add(x.getAbsolutePath());   // unknown: delete nothing
        }
        return r;
    }

    private static void prune(File dir, Set<String> keep) {
        File[] all = dir.listFiles();
        if (all == null) return;
        for (File f : all) {
            String p = f.getAbsolutePath();
            if (f.isFile() && !keep.contains(p) && !sLast.contains(p)) {
                //noinspection ResultOfMethodCallIgnored
                f.delete();
            }
        }
    }
}
