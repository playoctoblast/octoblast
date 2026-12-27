package com.octoblast.app;

import android.content.ContentProvider;
import android.content.ContentValues;
import android.database.Cursor;
import android.database.MatrixCursor;
import android.net.Uri;
import android.os.ParcelFileDescriptor;
import android.provider.OpenableColumns;

import java.io.File;
import java.io.FileNotFoundException;
import java.io.IOException;
import java.util.regex.Pattern;

/**
 * EVT-2 (docs/v35/EVT-2.md): hands the event calendar's ".ics" file to the system's calendar app. The app writes
 * {@code files/events/octoblast-<8 hex>.ics}; {@link OctoblastActivity#shareCalendarFile} puts the URI
 * {@code content://<package>.calendar/events/<name>} in an ACTION_VIEW intent with FLAG_GRANT_READ_URI_PERMISSION, so only the one app
 * that receives the intent can read that one file (a per-intent grant: the provider is not exported and declares no
 * grant-uri-permission). It is the AndroidX FileProvider's job done in 60 lines, because the build has no AndroidX.
 * Serves nothing but that name pattern in that one folder, read only, and refuses a name that is a link or leaves the folder.
 */
public class CalendarProvider extends ContentProvider {
    private static final Pattern NAME = Pattern.compile("octoblast-[0-9a-f]{8}\\.ics");

    @Override
    public boolean onCreate() {
        return true;
    }

    /** the file behind a URI of the form /events/<name>, or a SecurityException (never a path built from other text) */
    private File file(Uri uri) {
        if (getContext() == null) throw new SecurityException("no context");
        java.util.List<String> seg = uri.getPathSegments();
        if (seg.size() != 2 || !"events".equals(seg.get(0)) || !NAME.matcher(seg.get(1)).matches()) throw new SecurityException("bad uri");
        File dir = new File(getContext().getFilesDir(), "events");
        File f = new File(dir, seg.get(1));
        try {
            // the canonical file must still be inside the folder (a symbolic link elsewhere is refused)
            File canon = f.getCanonicalFile();
            if (!dir.getCanonicalFile().equals(canon.getParentFile())) throw new SecurityException("outside the folder");
        } catch (IOException e) {
            throw new SecurityException("unreadable");
        }
        return f;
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
        return "text/calendar";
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
