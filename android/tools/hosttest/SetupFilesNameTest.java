package com.octoblast.app;

import java.io.File;
import java.lang.reflect.Method;
import java.nio.charset.StandardCharsets;
import java.nio.file.Files;
import java.nio.file.Path;
import java.util.ArrayList;
import java.util.Arrays;
import java.util.HashSet;
import java.util.List;
import java.util.Set;

/**
 * AND-SEC host test (no device, no Android runtime): hostile display names from a system-picker provider must stay inside the app's
 * files/setup/ folder. Drives SetupFiles.safeName (package-private) and SetupFiles.target (private, by reflection), the two steps
 * that turn a provider's DISPLAY_NAME into a path; plus a real file-system check on a temporary folder: a rename onto a planted symlink
 * replaces the link and never writes through it. Run by android/tools/andsec_hosttest.py (javac against the SDK's android.jar).
 */
public final class SetupFilesNameTest {
    private static int fails = 0, checks = 0;

    private static void check(String what, boolean ok) {
        ++checks;
        if (!ok) {
            ++fails;
            System.out.println("FAIL  " + what);
        }
    }

    private static String rep(char c, int n) {
        char[] a = new char[n];
        Arrays.fill(a, c);
        return new String(a);
    }

    /** every property the app relies on */
    private static boolean sane(String s) {
        if (s == null || s.isEmpty() || s.length() > 64) return false;
        if (s.startsWith(".")) return false;                         // no hidden file, no "." / "..", never the ".tmp-" scratch names
        if (s.equals("..") || s.equals(".")) return false;
        for (int i = 0; i < s.length(); i++) {
            char c = s.charAt(i);
            boolean ok = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '.' || c == '-' || c == '_';
            if (!ok) return false;                                   // so: no '/', '\\', NUL, control, look-alike or RTL character
        }
        return true;
    }

    public static void main(String[] args) throws Exception {
        Method target = SetupFiles.class.getDeclaredMethod("target", File.class, String.class, Set.class, Set.class);
        target.setAccessible(true);
        Path tmp = Files.createTempDirectory("andsec_names_");
        File dir = new File(tmp.toFile(), "setup");
        check("setup folder created", dir.mkdirs());
        String canonDir = dir.getCanonicalPath();

        List<String> hostile = new ArrayList<String>(Arrays.asList(
            "../../etc/passwd", "../x", "..", ".", "...", "....//....//x", "/etc/passwd", "/", "//", "\\", "..\\..\\windows\\system32\\x",
            "C:\\boot.ini", "a/../../b", "x/../../../data/data/com.octoblast.app/files/launcher_settings.json", "launcher_settings.json",
            "../launcher_settings.json", "files/../launcher_settings.json", ".tmp-1234", ".tmp-", ".hidden", "-rf", "--help", "~", "$(id)", "`id`",
            "a;b", "a b", "a\nb", "a\rb", "a\tb", "a\0b", "\0", "\0\0../x", "x\0.nds", "%2e%2e%2f", "%2e%2e/%2e%2e/x", "..%2f..%2fx",
            "file:///data/x", "content://a/b", "COM1", "NUL", "con.txt", "a:b", "a*b?c", "a<b>c|d", "\"quoted\"",
            "\u2024\u2024/x",            // ONE DOT LEADER (looks like '.')
            "\uFF0E\uFF0E/\uFF0Fx",       // FULLWIDTH FULL STOP and SOLIDUS
            "\u2215etc\u2215passwd",      // DIVISION SLASH
            "\u2044x", "\u29F8x",         // FRACTION SLASH, BIG SOLIDUS
            "\u202Egnp.exe", "\u202Ex.nds\u202C", "\u200B", "\uFEFF.nds",   // RTL override, zero width, BOM
            "\u0130.nds", "\u00E7\u011F\u0131.nds",                         // Turkish letters
            "\uD83D\uDE00.nds", "\uD83D", "\uDE00\uD83D",                   // emoji, lone surrogates
            "", " ", "   ", "\u3000"));
        hostile.add(rep('a', 10000));
        hostile.add(rep('.', 10000));
        hostile.add(rep('/', 5000));
        hostile.add(rep('\u00E7', 3000) + ".nds");
        hostile.add(rep('a', 300) + "/../" + rep('b', 300));
        hostile.add("a." + rep('b', 255));
        hostile.add(rep('a', 63) + ".nds");
        hostile.add(rep('a', 64) + ".nds");
        hostile.add(rep('.', 70) + "nds");

        Set<String> seen = new HashSet<String>();
        for (String n : hostile) {
            String label = "name #" + seen.size() + " (" + n.length() + " chars)";
            String s = SetupFiles.safeName(n);
            check("safeName " + label + " -> safe form", sane(s));
            // the path the app would write: setup/<safe> and its collision variants -> always a direct child of setup/
            Set<String> keep = new HashSet<String>(), now = new HashSet<String>();
            for (int k = 0; k < 4; k++) {
                File f = (File) target.invoke(null, dir, s, keep, now);
                check("target " + label + " variant " + k + ": direct child of setup/",
                      f.getParentFile().getCanonicalPath().equals(canonDir) && f.getName().length() <= 255 && !f.getName().startsWith(".tmp-"));
                if (k == 0) check("target " + label + ": variant 0 keeps the safe name", f.getName().equals(s));
                check("target " + label + " variant " + k + ": a new name each time", keep.add(f.getAbsolutePath()));
            }
            seen.add(n);
        }
        check("safeName(\"../x\") is not a traversal", !SetupFiles.safeName("../x").contains("/") && SetupFiles.safeName("../x").equals("_x"));
        check("safeName(\"..\") is the placeholder", SetupFiles.safeName("..").equals("file"));
        check("safeName keeps the tail (extension) of a long name", SetupFiles.safeName(rep('a', 500) + ".nds").endsWith(".nds"));
        check("safeName of a name that is only look-alikes is not empty", !SetupFiles.safeName("\u2024\u2024\u2215").isEmpty());
        check("emoji (surrogate pair) becomes underscores, nothing else", SetupFiles.safeName("\uD83D\uDE00").equals("__"));
        check("a plain name is unchanged", SetupFiles.safeName("bios7.bin").equals("bios7.bin") && SetupFiles.safeName("Game-1_final.nds").equals("Game-1_final.nds"));
        boolean npe = false;
        try {
            SetupFiles.safeName(null);
        } catch (NullPointerException e) {
            npe = true;   // known, recorded (ANDSEC-N1): a provider with no display name AND no last path segment; stage() catches RuntimeException
        }
        check("safeName(null) behaviour is as recorded (NullPointerException, caught by stage())", npe);

        // collision handling never leaves the folder either (more than the 999 variants: the fallback name)
        Set<String> keep = new HashSet<String>(), now = new HashSet<String>();
        for (int k = 1; k < 1000; k++) keep.add(new File(dir, k == 1 ? "x.nds" : "x-" + k + ".nds").getAbsolutePath());
        File fb = (File) target.invoke(null, dir, "x.nds", keep, now);
        check("after 999 collisions the fallback name is still inside setup/", fb.getParentFile().getCanonicalPath().equals(canonDir) && fb.getName().startsWith("pick-"));

        // file system: a rename onto a planted symlink replaces the link; the file the link pointed at is untouched
        File outside = new File(tmp.toFile(), "outside.txt");
        Files.write(outside.toPath(), "OUTSIDE".getBytes(StandardCharsets.UTF_8));
        File link = new File(dir, "evil.nds");
        boolean linked = true;
        try {
            Files.createSymbolicLink(link.toPath(), outside.toPath());
        } catch (Exception e) {
            linked = false;
            System.out.println("skip  symlink case (cannot create a symlink here)");
        }
        if (linked) {
            File t = new File(dir, ".tmp-1");
            Files.write(t.toPath(), "PICKED".getBytes(StandardCharsets.UTF_8));
            File dst = (File) target.invoke(null, dir, SetupFiles.safeName("evil.nds"), new HashSet<String>(), new HashSet<String>());
            check("symlink case: the planted link is the chosen name", dst.getName().equals("evil.nds"));
            check("symlink case: renameTo succeeds", t.renameTo(dst));
            check("symlink case: the outside file is unchanged", new String(Files.readAllBytes(outside.toPath()), StandardCharsets.UTF_8).equals("OUTSIDE"));
            check("symlink case: the name now holds the picked bytes (the link is gone)", !Files.isSymbolicLink(dst.toPath())
                  && new String(Files.readAllBytes(dst.toPath()), StandardCharsets.UTF_8).equals("PICKED"));
        }
        // nothing outside setup/ was created by any of the above
        String[] top = tmp.toFile().list();
        Arrays.sort(top);
        check("nothing was created next to setup/ (only setup and outside.txt)", Arrays.equals(top, new String[] { "outside.txt", "setup" }));

        for (File f : dir.listFiles()) f.delete();
        dir.delete();
        outside.delete();
        tmp.toFile().delete();
        System.out.println("SetupFilesNameTest: " + (fails == 0 ? "PASS" : "FAIL (" + fails + ")") + ", " + checks + " checks");
        System.exit(fails == 0 ? 0 : 1);
    }
}
