package com.octoblast.app;

import java.nio.charset.StandardCharsets;

/** [3.7 Z-ANAHTAR] {@link OwnKeyCall} on the desk (no device): one request, its answer on one line. Run by android/tools/ownkey_hosttest.py against a
 *  server on 127.0.0.1. Arguments: METHOD URL KEY BODY TIMEOUT_MS CANCEL_AFTER_MS (-1 = never). */
public final class OwnKeyCallTest {
    public static void main(String[] a) throws Exception {
        final long t0 = System.nanoTime(), cut = Long.parseLong(a[5]);
        final OwnKeyCall c = OwnKeyCall.start(a[0], a[1], a[2], a[3].getBytes(StandardCharsets.UTF_8), Integer.parseInt(a[4]));
        if (c == null) {
            System.out.println("null");
            return;
        }
        byte[] r;
        while ((r = c.poll()) == null) {
            Thread.sleep(10);
            if (cut >= 0 && (System.nanoTime() - t0) / 1000000 > cut) c.cancel();
        }
        System.out.println(new String(r, StandardCharsets.UTF_8).replace('\n', '|') + "#" + (System.nanoTime() - t0) / 1000000);
        System.exit(0);
    }

    private OwnKeyCallTest() {
    }
}
