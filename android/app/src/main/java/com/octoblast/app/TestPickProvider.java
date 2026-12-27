package com.octoblast.app;

import android.content.ContentProvider;
import android.content.ContentValues;
import android.content.pm.ApplicationInfo;
import android.database.Cursor;
import android.database.MatrixCursor;
import android.net.Uri;
import android.os.ParcelFileDescriptor;
import android.provider.OpenableColumns;

import java.io.File;
import java.io.FileNotFoundException;

/**
 * AND-7, TEST builds only: serves the files under {@code files/test_pick_src/} as {@code content://<package>.testpick/f/<name>}
 * with the two columns and the read stream a document provider gives (display name, size, openInputStream), so the app's
 * copy code is exercised on real content URIs without the system picker (another app's UI; the test phone stays locked).
 * Not exported; it refuses every call unless the app is debuggable, so a release build carries it inert.
 */
public class TestPickProvider extends ContentProvider {
    @Override
    public boolean onCreate() {
        return true;
    }

    private File file(Uri uri) {
        if (getContext() == null || !TestGate.open(getContext())) {
            throw new SecurityException("test provider: TEST app only");
        }
        String n = uri.getLastPathSegment();
        if (n == null || n.contains("/") || n.startsWith(".")) throw new SecurityException("bad name");
        return new File(new File(getContext().getFilesDir(), "test_pick_src"), n);
    }

    @Override
    public Cursor query(Uri uri, String[] projection, String selection, String[] selectionArgs, String sortOrder) {
        File f = file(uri);
        if (!f.isFile()) return null;
        MatrixCursor c = new MatrixCursor(new String[] { OpenableColumns.DISPLAY_NAME, OpenableColumns.SIZE });
        c.addRow(new Object[] { f.getName(), f.length() });
        return c;
    }

    @Override
    public ParcelFileDescriptor openFile(Uri uri, String mode) throws FileNotFoundException {
        if (!"r".equals(mode)) throw new SecurityException("read only");
        return ParcelFileDescriptor.open(file(uri), ParcelFileDescriptor.MODE_READ_ONLY);
    }

    @Override
    public String getType(Uri uri) {
        return "application/octet-stream";
    }

    @Override
    public Uri insert(Uri uri, ContentValues values) {
        throw new UnsupportedOperationException();
    }

    @Override
    public int delete(Uri uri, String selection, String[] selectionArgs) {
        throw new UnsupportedOperationException();
    }

    @Override
    public int update(Uri uri, ContentValues values, String selection, String[] selectionArgs) {
        throw new UnsupportedOperationException();
    }
}
