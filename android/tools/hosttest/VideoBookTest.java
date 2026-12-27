package com.octoblast.app;

import java.io.File;
import java.io.IOException;
import java.nio.file.Files;
import java.util.HashMap;
import java.util.HashSet;
import java.util.Map;
import java.util.Set;
import java.util.TreeMap;

/** [3.7 P-GALERI2] {@link VideoBook} with a fake gallery (no device): what an app's next start may remove, one copy per older video, one question.
 *  Run by android/tools/gal_hosttest.py. */
public final class VideoBookTest {
    private static int fails = 0, checks = 0;

    private static void check(String what, boolean ok) {
        ++checks;
        if (!ok) {
            ++fails;
            System.out.println("FAIL  " + what);
        }
    }

    private static final class Killed extends RuntimeException {
        private static final long serialVersionUID = 1;
    }

    /** the phone: the gallery and the app's settings live over a "kill" (a new VideoBook on the same phone) */
    private static final class Phone implements VideoBook.Store {
        final Map<String, Set<String>> prefs = new HashMap<String, Set<String>>();
        final Map<String, VideoBook.State> rows = new TreeMap<String, VideoBook.State>();
        boolean keepsOld, refuseShow, killAtShow, blind;
        int copies, ids;
        VideoBook book = new VideoBook(this);

        VideoBook restart() {
            return book = new VideoBook(this);
        }

        int shown() {
            int n = 0;
            for (VideoBook.State s : rows.values()) if (s == VideoBook.State.SHOWN) ++n;
            return n;
        }

        @Override
        public Set<String> load(String key) {
            return prefs.containsKey(key) ? new HashSet<String>(prefs.get(key)) : new HashSet<String>();
        }

        @Override
        public void save(String key, Set<String> v) {
            prefs.put(key, new HashSet<String>(v));
        }

        @Override
        public VideoBook.State state(String id) {
            return blind ? VideoBook.State.UNKNOWN : rows.containsKey(id) ? rows.get(id) : VideoBook.State.GONE;
        }

        @Override
        public boolean remove(String id) {
            return rows.remove(id) != null;
        }

        @Override
        public String copy(File f) {
            String id = "content://media/" + ++ids;
            book.writing(id, true);
            rows.put(id, VideoBook.State.WRITING);
            ++copies;
            return id;
        }

        @Override
        public boolean show(String id) {
            if (refuseShow) return false;
            rows.put(id, VideoBook.State.SHOWN);
            if (killAtShow) throw new Killed();
            return true;
        }

        @Override
        public boolean delete(File f) {
            return !keepsOld && f.delete();
        }
    }

    // REV-GAL-1: the next start removes only what is unfinished and ours
    private static void discard() {
        Phone p = new Phone();
        p.book.writing("a", true);
        p.rows.put("a", VideoBook.State.SHOWN);     // killed between "shown" and "forgotten"
        p.book.writing("b", true);
        p.rows.put("b", VideoBook.State.WRITING);   // killed while it was written
        p.book.writing("c", true);                  // gone already
        p.book.writing("d", true);
        p.rows.put("d", VideoBook.State.FOREIGN);
        VideoBook b = p.restart();
        for (String id : p.load(VideoBook.PENDING)) check("done with " + id, b.discard(id));
        check("the finished video stays", p.rows.get("a") == VideoBook.State.SHOWN);
        check("the half one goes", !p.rows.containsKey("b"));
        check("another app's entry stays", p.rows.containsKey("d"));
        check("nothing is remembered", p.load(VideoBook.PENDING).isEmpty());
        p.book.writing("e", true);
        p.rows.put("e", VideoBook.State.WRITING);
        p.blind = true;
        check("not readable: not done", !b.discard("e"));
        p.blind = false;
        check("not readable: kept and remembered", p.rows.containsKey("e") && p.load(VideoBook.PENDING).contains("e"));
    }

    private static File old(File dir, String name, int n) throws IOException {
        File f = new File(dir, name);
        Files.write(f.toPath(), new byte[n]);
        return f;
    }

    // REV-GAL-4: one copy per older video
    private static void moves(File dir) throws IOException {
        Phone p = new Phone();
        File f = old(dir, "a.mp4", 10);
        check("moved", p.book.move(f, true) && p.shown() == 1 && !f.exists());
        check("nothing remembered", p.load(VideoBook.MOVES).isEmpty() && p.load(VideoBook.PENDING).isEmpty());

        f = old(dir, "b.mp4", 11);
        p.keepsOld = true;
        check("arrived, the old file could not be deleted", p.book.move(f, true) && f.exists());
        for (int k = 0; k < 3; ++k) check("next start: not again", !p.restart().move(f, true));
        check("next start: no second copy", p.copies == 2 && p.shown() == 2);
        p.rows.clear();   // the player deleted the videos in the gallery
        p.keepsOld = false;
        check("the old file goes, the video does not come back", !p.restart().move(f, false) && !f.exists() && p.copies == 2 && p.load(VideoBook.MOVES).isEmpty());

        f = old(dir, "c.mp4", 12);
        p.killAtShow = true;
        try {
            p.book.move(f, true);
            check("killed", false);
        } catch (Killed e) {
            check("killed after it was shown", f.exists() && p.shown() == 1);
        }
        p.killAtShow = false;
        for (String id : p.load(VideoBook.PENDING)) p.restart().discard(id);
        check("after the kill: no second copy, the old file goes", !p.book.move(f, true) && p.copies == 3 && p.shown() == 1 && !f.exists());

        f = old(dir, "d.mp4", 13);
        p.refuseShow = true;
        check("not shown: the old file stays, nothing half stays", !p.book.move(f, true) && f.exists() && p.rows.size() == 1 && p.load(VideoBook.MOVES).isEmpty());
        p.refuseShow = false;
        check("no room", !p.book.move(f, false) && f.exists() && p.copies == 4);
        p.save(VideoBook.MOVES, new HashSet<String>(java.util.Arrays.asList("13\nd.mp4\ncontent://media/99")));   // noted, but the copy is not there
        p.blind = true;
        check("not readable: wait", !p.book.move(f, true) && f.exists() && p.copies == 4);
        p.blind = false;
        check("a note without its copy: copied", p.restart().move(f, true) && !f.exists() && p.copies == 5);
    }

    // REV-GAL-2: Android 8 / 9
    private static void question(File dir) throws IOException {
        Phone p = new Phone();
        check("no folder", !p.book.askNow(false, new File(dir, "none")));
        check("empty", !p.book.askNow(false, dir));
        old(dir, "x.part.mp4", 5);
        old(dir, "x.txt", 5);
        old(dir, "y.mp4", 0);
        check("no finished video", !p.book.askNow(false, dir));
        old(dir, "x.mp4", 5);
        check("half written by an older TEST build: nothing to ask", !p.book.askNow(false, dir));
        Files.write(new File(dir, "x.mp4").toPath(), mp4("ftyp", 16, "mdat", 40, "moov", 24));
        check("allowed: nothing to ask", !p.book.askNow(true, dir));
        check("asked", p.book.askNow(false, dir));
        check("once", !p.book.askNow(false, dir) && !p.restart().askNow(false, dir));
        check("the videos are there", new File(dir, "x.mp4").exists());
    }

    /** the boxes of a file: type, length */
    private static byte[] mp4(Object... box) {
        java.nio.ByteBuffer b = java.nio.ByteBuffer.allocate(4096);
        for (int i = 0; i < box.length; i += 2) {
            final int n = (Integer) box[i + 1], at = b.position();
            b.putInt(n).put(((String) box[i]).getBytes(java.nio.charset.StandardCharsets.US_ASCII));
            b.position(at + (n < 8 ? 8 : n));
        }
        return java.util.Arrays.copyOf(b.array(), b.position());
    }

    // GAL-5: only a video that has its index goes to the gallery
    private static void whole(File dir) throws IOException {
        final File f = new File(dir, "w.mp4");
        final Object[][] good = {{"ftyp", 16, "mdat", 40, "moov", 24}, {"ftyp", 16, "moov", 24, "mdat", 40}, {"ftyp", 16, "free", 32, "mdat", 40, "moov", 0}};
        for (Object[] g : good) {
            Files.write(f.toPath(), mp4(g));
            check("whole " + java.util.Arrays.toString(g), VideoBook.finished(f));
        }
        byte[] wide = mp4("ftyp", 16, "mdat", 1, "xxxx", 24, "moov", 24);   // a 64-bit length: 8 + 8 + 16 bytes
        java.nio.ByteBuffer.wrap(wide).putLong(24, 32);
        Files.write(f.toPath(), wide);
        check("whole, a 64-bit mdat", VideoBook.finished(f));
        final Object[][] bad = {{"ftyp", 16, "mdat", 40}, {"ftyp", 16, "mdat", 0, "xxxx", 24}, {"ftyp", 16, "free", 32}, {"ftyp", 16, "mdat", 4, "moov", 24}};
        for (Object[] b : bad) {
            Files.write(f.toPath(), mp4(b));
            check("half " + java.util.Arrays.toString(b), !VideoBook.finished(f));
        }
        final byte[] cut = java.util.Arrays.copyOf(mp4("ftyp", 16, "mdat", 400, "moov", 24), 200);
        Files.write(f.toPath(), cut);
        check("half, the data cut off", !VideoBook.finished(f));
        check("left where it is", f.exists());
    }

    public static void main(String[] args) throws IOException {
        File t = new File(args[0]);
        File a = new File(t, "a"), b = new File(t, "b"), c = new File(t, "c");
        if (!a.mkdirs() || !b.mkdirs() || !c.mkdirs()) throw new IOException("scratch");
        discard();
        moves(a);
        question(b);
        whole(c);
        System.out.println("VideoBookTest: " + checks + " checks, " + fails + " failed");
        System.exit(fails == 0 ? 0 : 1);
    }
}
