package axrb.test.platform;

import android.content.ContentProvider;
import android.content.ContentValues;
import android.database.Cursor;
import android.database.MatrixCursor;
import android.net.Uri;
import android.os.Bundle;
import android.os.CancellationSignal;
import android.os.ParcelFileDescriptor;
import java.io.File;
import java.io.FileNotFoundException;
import java.util.Arrays;
import java.util.Map;
import java.util.TreeMap;

/** A provider of the app's manifest: short texts by number, each a file as well. */
public final class Notes extends ContentProvider {
    static final Uri ALL = Uri.parse("content://axrb.test.platform.notes/notes");

    private final Map<Long, String> notes = new TreeMap<>();
    private long last;
    /** What the last call got besides the address. */
    String got = "";

    @Override
    public boolean onCreate() {
        return true;
    }

    @Override
    public Cursor query(Uri uri, String[] projection, String selection, String[] args, String order) {
        got = selection + " " + Arrays.toString(args) + " " + order;
        final MatrixCursor c = new MatrixCursor(new String[] {"_id", "text"});
        notes.forEach((id, text) -> {
            if (args == null || text.equals(args[0])) c.addRow(new Object[] {id, text});
        });
        return c;
    }

    @Override
    public Cursor query(Uri uri, String[] projection, Bundle args, CancellationSignal signal) {
        final Cursor c = super.query(uri, projection, args, signal);
        if (args != null && args.containsKey("limit")) got += " limit " + args.getInt("limit");
        if (signal != null) got += " with a signal";
        return c;
    }

    @Override
    public String getType(Uri uri) {
        return "text/plain";
    }

    @Override
    public String[] getStreamTypes(Uri uri, String filter) {
        return "text/*".equals(filter) ? new String[] {"text/plain"} : null;
    }

    @Override
    public Uri insert(Uri uri, ContentValues values) {
        if (values.getAsString("text") == null) return null;
        notes.put(++last, values.getAsString("text"));
        return Uri.withAppendedPath(uri, Long.toString(last));
    }

    @Override
    public int delete(Uri uri, String selection, String[] args) {
        got = selection + " " + Arrays.toString(args);
        final int before = notes.size();
        notes.values().removeIf(text -> args == null || text.equals(args[0]));
        return before - notes.size();
    }

    @Override
    public int update(Uri uri, ContentValues values, String selection, String[] args) {
        got = selection + " " + Arrays.toString(args);
        int n = 0;
        for (final Map.Entry<Long, String> note : notes.entrySet()) {
            if (args != null && !note.getValue().equals(args[0])) continue;
            note.setValue(values.getAsString("text"));
            ++n;
        }
        return n;
    }

    @Override
    public ParcelFileDescriptor openFile(Uri uri, String mode) throws FileNotFoundException {
        return ParcelFileDescriptor.open(new File(getContext().getCacheDir(), "note" + uri.getLastPathSegment()),
                ParcelFileDescriptor.parseMode(mode));
    }

    @Override
    public Bundle call(String method, String arg, Bundle extras) {
        if (!"count".equals(method)) return null;
        final Bundle result = new Bundle();
        result.putString("answer", arg + " " + notes.size() + " " + extras);
        return result;
    }
}
