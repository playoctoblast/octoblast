package com.octoblast.app;

import java.io.File;
import java.io.IOException;
import java.io.RandomAccessFile;
import java.util.HashSet;
import java.util.Set;

/**
 * [3.7 P-GALERI2] (docs/v37/P-GALERI2.md) what the app remembers about its videos over a kill, and the rules that decide what may go:
 * <ul>
 * <li>only an entry that is still unfinished and that this app wrote is ever removed ({@link #discard}); a finished one is just forgotten</li>
 * <li>an older video of the hidden folder has one copy in the gallery: the copy is noted before it is shown, so a kill or a failed delete after
 * that does not make a second one at the next start; only the old file is removed then ({@link #move})</li>
 * <li>Android 8 / 9: the storage permission for the older videos is asked once ({@link #askNow})</li>
 * </ul>
 * No Android API here: android/tools/gal_hosttest.py runs it on the desk with a fake gallery. {@link Gallery} is the real one.
 */
final class VideoBook {
    static final String PENDING = "pending", MOVES = "moves", ASKED = "asked_old";

    enum State {
        WRITING,   // unfinished, written by this app
        SHOWN,     // finished: the player sees it
        GONE,      // there is no such entry
        FOREIGN,   // not this app's
        UNKNOWN    // cannot be read now
    }

    interface Store {
        Set<String> load(String key);

        void save(String key, Set<String> v);

        State state(String id);

        /** an unfinished entry; true = it is gone */
        boolean remove(String id);

        /** a new unfinished entry with every byte of the file, noted with {@link VideoBook#writing}; null = no */
        String copy(File f);

        /** true = the player sees it now */
        boolean show(String id);

        boolean delete(File f);
    }

    private final Store s;

    VideoBook(Store s) {
        this.s = s;
    }

    private synchronized void set(String key, String v, boolean on) {
        Set<String> x = new HashSet<String>(s.load(key));
        if (on ? x.add(v) : x.remove(v)) s.save(key, x);
    }

    void writing(String id, boolean on) {
        set(PENDING, id, on);
    }

    /** an entry that was not published, now or in an app that was killed; true = done with it, false = the next start tries again */
    boolean discard(String id) {
        final State st = s.state(id);
        if (st == State.UNKNOWN || (st == State.WRITING && !s.remove(id))) return false;
        writing(id, false);
        return true;
    }

    // a move: "<length>\n<name>\n<id>", "+<id>" once the player sees the copy; name and id have no line break
    private static String key(File f) {
        return f.length() + "\n" + f.getName() + "\n";
    }

    private String noted(File f) {
        String r = null;
        for (String m : s.load(MOVES))
            if (m.startsWith(key(f)) && (r == null || m.startsWith(key(f) + "+"))) r = m;
        return r;
    }

    /** one older video into the gallery; true = it arrived there now */
    boolean move(File f, boolean room) {
        final String was = noted(f);
        if (was != null) {
            final String id = was.substring(key(f).length());
            final boolean arrived = id.startsWith("+");   // whatever the player did with it since then
            final State st = arrived ? State.SHOWN : s.state(id);
            if (st == State.UNKNOWN) return false;
            if (st == State.SHOWN) {   // only the old file is left over
                old(f, was);
                return false;
            }
            if (!discard(id)) return false;
            set(MOVES, was, false);
        }
        if (!room) return false;
        final String id = s.copy(f);
        if (id == null) return false;
        final String now = key(f) + id, seen = key(f) + "+" + id;
        set(MOVES, now, true);
        if (!s.show(id) && s.state(id) != State.SHOWN) {
            if (discard(id)) set(MOVES, now, false);
            return false;
        }
        writing(id, false);
        set(MOVES, seen, true);
        set(MOVES, now, false);
        old(f, seen);
        return true;
    }

    private void old(File f, String note) {
        if (s.delete(f)) set(MOVES, note, false);
    }

    /** the hidden folder's finished videos */
    static boolean finished(File f) {
        return f.isFile() && f.getName().endsWith(".mp4") && !f.getName().endsWith(".part.mp4") && f.length() > 0 && whole(f);
    }

    /**
     * [3.7 P-CILA3] (GAL-5) an MP4 whose writer finished: it has its index, the "moov" box, which is written last. An older TEST build wrote a clip
     * under its final name, so one it was killed in looks finished by its name and plays nowhere. Such a file is left where it is.
     */
    static boolean whole(File f) {
        try (RandomAccessFile r = new RandomAccessFile(f, "r")) {
            final long end = r.length();
            for (long at = 0; end - at >= 8; ) {
                r.seek(at);
                long n = r.readInt() & 0xFFFFFFFFL;
                final int type = r.readInt();
                if (n == 1 && end - at >= 16) n = r.readLong();
                else if (n == 0) n = end - at;   // the last box: to the end of the file
                if (n < 8 || n > end - at) return false;
                if (type == 0x6D6F6F76) return true;
                at += n;
            }
        } catch (IOException e) {
            return false;
        }
        return false;
    }

    /** the player opened Tekrarlar: ask for the gallery because of older videos? Once in the app's life; making a video asks as before */
    boolean askNow(boolean allowed, File clips) {
        if (allowed || clips == null || !s.load(ASKED).isEmpty()) return false;
        final File[] all = clips.listFiles();
        if (all == null) return false;
        for (File f : all) {
            if (finished(f)) {
                set(ASKED, "1", true);
                return true;
            }
        }
        return false;
    }
}
