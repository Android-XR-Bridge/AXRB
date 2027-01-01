package axrb.test.platform;

import static axrb.test.platform.MainActivity.fails;
import static axrb.test.platform.MainActivity.same;

import android.content.ContentProviderClient;
import android.content.ContentResolver;
import android.content.ContentValues;
import android.content.Context;
import android.content.res.AssetFileDescriptor;
import android.database.Cursor;
import android.net.Uri;
import android.os.Bundle;
import android.os.CancellationSignal;
import android.os.OperationCanceledException;
import android.os.ParcelFileDescriptor;
import java.io.FileNotFoundException;
import java.io.IOException;
import java.io.InputStream;
import java.io.OutputStream;
import java.util.Arrays;

/** The ways to reach a content provider: ContentProviderClient and ContentResolver. */
final class Providers {
    private static final Uri ALL = Notes.ALL, NOWHERE = Uri.parse("content://axrb.test.nothing/a");

    private Providers() {}

    static void run(Context context) throws Exception {
        final ContentResolver resolver = context.getContentResolver();
        acquired(resolver);
        rows(resolver);
        files(resolver);
        canceled(resolver);
        unknown(resolver);
    }

    private static ContentValues text(String text) {
        final ContentValues values = new ContentValues();
        values.put("text", text);
        return values;
    }

    private static Bundle where(String selection, String... args) {
        final Bundle bundle = new Bundle();
        bundle.putString(ContentResolver.QUERY_ARG_SQL_SELECTION, selection);
        bundle.putStringArray(ContentResolver.QUERY_ARG_SQL_SELECTION_ARGS, args);
        return bundle;
    }

    private static String texts(Cursor cursor) {
        final StringBuilder all = new StringBuilder();
        try (cursor) {
            while (cursor.moveToNext()) all.append(cursor.getString(cursor.getColumnIndexOrThrow("text"))).append(' ');
        }
        return all.toString().trim();
    }

    private static String read(AssetFileDescriptor file) throws IOException {
        try (InputStream in = file.createInputStream()) {
            return new String(in.readAllBytes());
        }
    }

    private static void acquired(ContentResolver resolver) throws Exception {
        for (final ContentProviderClient client : new ContentProviderClient[] {resolver.acquireContentProviderClient(ALL),
                resolver.acquireContentProviderClient(ALL.getAuthority()), resolver.acquireUnstableContentProviderClient(ALL),
                resolver.acquireUnstableContentProviderClient(ALL.getAuthority())}) {
            same(client.getLocalContentProvider() instanceof Notes, true);
            same(client.getType(ALL), "text/plain");
            same(client.release(), true);
            same(client.release(), false);
            client.close();
        }
        try (ContentProviderClient client = resolver.acquireContentProviderClient(ALL)) {
            client.close();
            same(client.release(), false);
        }
        same(resolver.acquireContentProviderClient(NOWHERE), null);
        same(resolver.acquireContentProviderClient("axrb.test.nothing"), null);
        same(resolver.acquireUnstableContentProviderClient(NOWHERE), null);
        same(resolver.acquireUnstableContentProviderClient("axrb.test.nothing"), null);
        same(resolver.acquireContentProviderClient(Uri.parse("file:///a")), null);
        fails(NullPointerException.class, () -> resolver.acquireContentProviderClient((Uri) null));
        fails(NullPointerException.class, () -> resolver.acquireUnstableContentProviderClient((String) null));
    }

    private static void rows(ContentResolver resolver) throws Exception {
        try (ContentProviderClient client = resolver.acquireUnstableContentProviderClient(ALL)) {
            final Notes notes = (Notes) client.getLocalContentProvider();
            same(client.insert(ALL, text("one")), Uri.withAppendedPath(ALL, "1"));
            same(resolver.insert(ALL, text("two"), new Bundle()), Uri.withAppendedPath(ALL, "2"));
            // Counted whether the provider took them or not.
            same(client.bulkInsert(ALL, new ContentValues[] {text("three"), new ContentValues()}), 2);
            same(resolver.bulkInsert(ALL, new ContentValues[] {text("three")}), 1);
            same(texts(client.query(ALL, null, null, null, null)), "one two three three");
            same(notes.got, "null null null");
            same(texts(client.query(ALL, null, "text=?", new String[] {"three"}, "_id", new CancellationSignal())), "three three");
            same(notes.got, "text=? [three] _id with a signal");
            final Bundle args = where("text=?", "two");
            args.putInt("limit", 5);
            for (final boolean direct : new boolean[] {false, true}) {
                same(texts(direct ? resolver.query(ALL, null, args, null) : client.query(ALL, null, args, null)), "two");
                same(notes.got, "text=? [two] null limit 5");
            }
            same(texts(resolver.query(ALL, null, "text=?", new String[] {"one"}, null, new CancellationSignal())), "one");
            same(notes.got, "text=? [one] null with a signal");
            same(client.update(ALL, text("2"), "text=?", new String[] {"two"}), 1);
            same(client.update(ALL, text("two"), where("text=?", "2")), 1);
            same(resolver.update(ALL, text("3"), where("text=?", "three")), 2);
            same(notes.got, "text=? [three]");
            same(client.call("count", "of", null).getString("answer"), "of 4 null");
            same(client.call(ALL.getAuthority(), "count", "of", null).getString("answer"), "of 4 null");
            same(resolver.call(ALL.getAuthority(), "count", "of", null).getString("answer"), "of 4 null");
            same(client.call("nothing", null, null), null);
            same(client.delete(ALL, "text=?", new String[] {"one"}), 1);
            same(client.delete(ALL, where("text=?", "two")), 1);
            same(resolver.delete(ALL, where("text=?", "none")), 0);
            same(resolver.delete(ALL, (Bundle) null), 2);
            same(notes.got, "null null");
            same(client.canonicalize(ALL), null);
            same(client.uncanonicalize(ALL), ALL);
            same(resolver.canonicalize(ALL), null);
            same(resolver.uncanonicalize(ALL), ALL);
            same(client.refresh(ALL, null, null) || resolver.refresh(ALL, null, null), false);
        }
    }

    private static void files(ContentResolver resolver) throws Exception {
        final Uri file = Uri.withAppendedPath(ALL, "7");
        try (ContentProviderClient client = resolver.acquireContentProviderClient(file)) {
            try (ParcelFileDescriptor out = client.openFile(file, "rwt"); OutputStream stream = new ParcelFileDescriptor.AutoCloseOutputStream(out)) {
                stream.write("seven".getBytes());
            }
            same(read(client.openAssetFile(file, "r")), "seven");
            same(read(client.openTypedAssetFileDescriptor(file, "*/*", null)), "seven");
            same(read(client.openTypedAssetFileDescriptor(file, "text/*", null, new CancellationSignal())), "seven");
            same(read(resolver.openTypedAssetFileDescriptor(file, "text/plain", null)), "seven");
            same(read(resolver.openAssetFileDescriptor(file, "r", new CancellationSignal())), "seven");
            try (InputStream in = resolver.openInputStream(file)) {
                same(new String(in.readAllBytes()), "seven");
            }
            fails(FileNotFoundException.class, () -> client.openTypedAssetFileDescriptor(file, "image/*", null));
            fails(FileNotFoundException.class, () -> resolver.openTypedAssetFileDescriptor(file, "image/*", null));
            fails(FileNotFoundException.class, () -> client.openFile(Uri.withAppendedPath(ALL, "8"), "r"));
            same(Arrays.toString(client.getStreamTypes(file, "text/*")), "[text/plain]");
            same(Arrays.toString(resolver.getStreamTypes(file, "text/*")), "[text/plain]");
            same(resolver.getStreamTypes(file, "image/*"), null);
        }
    }

    private static void canceled(ContentResolver resolver) {
        final CancellationSignal signal = new CancellationSignal();
        signal.cancel();
        final ContentProviderClient client = resolver.acquireContentProviderClient(ALL);
        final Uri file = Uri.withAppendedPath(ALL, "7");
        fails(OperationCanceledException.class, () -> client.query(ALL, null, null, null, null, signal));
        fails(OperationCanceledException.class, () -> resolver.query(ALL, null, null, null, null, signal));
        fails(OperationCanceledException.class, () -> resolver.query(ALL, null, null, signal));
        fails(OperationCanceledException.class, () -> client.openFile(file, "r", signal));
        fails(OperationCanceledException.class, () -> resolver.openFileDescriptor(file, "r", signal));
        fails(OperationCanceledException.class, () -> resolver.openTypedAssetFileDescriptor(file, "*/*", null, signal));
        client.close();
    }

    private static void unknown(ContentResolver resolver) {
        same(resolver.query(NOWHERE, null, null, null), null);
        same(resolver.getStreamTypes(NOWHERE, "*/*"), null);
        same(resolver.canonicalize(NOWHERE), null);
        same(resolver.refresh(NOWHERE, null, null), false);
        fails(IllegalArgumentException.class, () -> resolver.insert(NOWHERE, text("a"), null));
        fails(IllegalArgumentException.class, () -> resolver.bulkInsert(NOWHERE, new ContentValues[] {text("a")}));
        fails(IllegalArgumentException.class, () -> resolver.update(NOWHERE, text("a"), null));
        fails(IllegalArgumentException.class, () -> resolver.delete(NOWHERE, (Bundle) null));
        fails(IllegalArgumentException.class, () -> resolver.call("axrb.test.nothing", "count", null, null));
        fails(FileNotFoundException.class, () -> resolver.openTypedAssetFileDescriptor(NOWHERE, "*/*", null));
        fails(FileNotFoundException.class, () -> resolver.openFileDescriptor(NOWHERE, "r", null));
    }
}
