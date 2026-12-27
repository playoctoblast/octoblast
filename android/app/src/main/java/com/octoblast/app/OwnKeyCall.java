package com.octoblast.app;

import java.io.ByteArrayOutputStream;
import java.io.IOException;
import java.io.InputStream;
import java.io.OutputStream;
import java.net.ConnectException;
import java.net.HttpRetryException;
import java.net.HttpURLConnection;
import java.net.NoRouteToHostException;
import java.net.URL;
import java.net.UnknownHostException;
import java.nio.charset.StandardCharsets;

import javax.net.ssl.HttpsURLConnection;
import javax.net.ssl.SSLException;

/**
 * [3.7 Z-ANAHTAR] (docs/v37/Z-ANAHTAR.md) one request to Claude with the player's own key, on a thread of its own: {@link #start}, then {@link #poll}
 * until it has an answer, {@link #cancel} ends it at once. HttpsURLConnection: the system checks the certificate and the host's name, no redirect
 * is followed, no cache, no cookies (the app sets no CookieHandler). The body has a fixed length, so the system never sends it a second time by itself.
 * <p>
 * The answer: "kind\nstatus\nretry-after\nx-should-retry\n" and the body's bytes; kind = http | lost (sent or maybe sent, no whole answer) | unsent | cert |
 * cancelled. Nothing of the key, of an address or of an exception's text is logged or returned.
 * <p>
 * No Android API here: android/tools/ownkey_hosttest.py runs it on the desk against a server of its own on 127.0.0.1.
 */
final class OwnKeyCall {
    private static final int BODY_MAX = 4 << 20;

    private final HttpURLConnection c;
    private final byte[] body;
    private byte[] answer;
    private volatile boolean cancelled, connected;

    private OwnKeyCall(HttpURLConnection c, byte[] body) {
        this.c = c;
        this.body = body;
    }

    /** `key` is only put into the request's header; null = the request could not even be built */
    static OwnKeyCall start(String method, String url, String key, byte[] body, int timeoutMs) {
        final OwnKeyCall o;
        try {
            final HttpURLConnection c = (HttpURLConnection) new URL(url).openConnection();
            if (url.startsWith("https:") && !(c instanceof HttpsURLConnection)) return null;
            c.setRequestMethod(method);
            c.setInstanceFollowRedirects(false);
            c.setUseCaches(false);
            c.setAllowUserInteraction(false);
            c.setConnectTimeout(Math.min(timeoutMs, 15000));
            c.setReadTimeout(timeoutMs);
            c.setRequestProperty("Authorization", "Bearer " + key);
            c.setRequestProperty("anthropic-version", "2026-10-21");
            c.setRequestProperty("Content-Type", "application/json");
            c.setRequestProperty("Accept", "application/json");
            c.setRequestProperty("Accept-Encoding", "identity");
            c.setRequestProperty("User-Agent", "octoblast-spiker/1");
            c.setRequestProperty("Connection", "close");
            if (body.length > 0) {
                c.setDoOutput(true);
                c.setFixedLengthStreamingMode(body.length);
            }
            o = new OwnKeyCall(c, body);
        } catch (IOException | RuntimeException e) {
            return null;
        }
        final Thread t = new Thread(new Runnable() {
            @Override
            public void run() {
                o.run();
            }
        }, "own-key");
        t.setDaemon(true);
        t.start();
        return o;
    }

    synchronized byte[] poll() {
        return answer;
    }

    void cancel() {
        cancelled = true;
        new Thread(new Runnable() {   // disconnect() may wait for the socket: not on the caller's thread
            @Override
            public void run() {
                c.disconnect();
            }
        }, "own-key-cut").start();
        done("cancelled", 0, null, null, new byte[0]);
    }

    private void run() {
        try {
            c.connect();
            connected = true;
            if (cancelled) return;
            if (body.length > 0) {
                final OutputStream out = c.getOutputStream();
                out.write(body);
                out.close();
            }
            final int status = c.getResponseCode();
            final InputStream in = status >= 400 ? c.getErrorStream() : c.getInputStream();
            final ByteArrayOutputStream got = new ByteArrayOutputStream();
            if (in != null) {
                final byte[] b = new byte[16384];
                for (int n; (n = in.read(b)) > 0; ) {
                    got.write(b, 0, n);
                    if (got.size() > BODY_MAX) throw new IOException();
                }
            }
            if (status == 200 && c.getContentLength() > got.size()) throw new IOException();   // cut off on the way (an error's text may stay unread: Java drops a 401's)
            done("http", status, c.getHeaderField("retry-after"), c.getHeaderField("x-should-retry"), got.toByteArray());
        } catch (HttpRetryException e) {   // an error answer to a body that is not sent again: its status is the answer
            done("http", e.responseCode(), null, null, new byte[0]);
        } catch (SSLException e) {
            done(connected ? "lost" : "cert", 0, null, null, new byte[0]);
        } catch (ConnectException | UnknownHostException | NoRouteToHostException e) {
            done(connected ? "lost" : "unsent", 0, null, null, new byte[0]);
        } catch (IOException | RuntimeException e) {
            done(connected ? "lost" : "unsent", 0, null, null, new byte[0]);
        } finally {
            c.disconnect();
        }
    }

    private static String word(String s) {   // a header's value: one short line of ASCII
        return s == null ? "" : s.replaceAll("[^!-~]", "").substring(0, Math.min(40, s.replaceAll("[^!-~]", "").length()));
    }

    private synchronized void done(String kind, int status, String after, String retry, byte[] b) {
        if (answer != null) return;
        final byte[] head = (kind + "\n" + status + "\n" + word(after) + "\n" + word(retry) + "\n").getBytes(StandardCharsets.US_ASCII);
        answer = new byte[head.length + b.length];
        System.arraycopy(head, 0, answer, 0, head.length);
        System.arraycopy(b, 0, answer, head.length, b.length);
    }
}
