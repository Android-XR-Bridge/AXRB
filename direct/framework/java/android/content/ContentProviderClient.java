package android.content;

import android.content.res.AssetFileDescriptor;
import android.database.Cursor;
import android.net.Uri;
import android.os.Bundle;
import android.os.CancellationSignal;
import android.os.ParcelFileDescriptor;
import com.axrb.runtime.BuiltInProvider;
import java.io.FileNotFoundException;
import java.util.concurrent.atomic.AtomicBoolean;

/** One provider, for several calls. It runs in the app's process, so nothing has to be held or given back. */
public class ContentProviderClient implements AutoCloseable {
    private final ContentProvider mProvider;
    private final String mAuthority;
    private final AtomicBoolean mClosed = new AtomicBoolean();

    ContentProviderClient(ContentProvider provider, String authority) {
        mProvider = provider;
        mAuthority = authority;
    }

    public Cursor query(Uri url, String[] projection, String selection, String[] selectionArgs, String sortOrder) {
        return query(url, projection, selection, selectionArgs, sortOrder, null);
    }

    public Cursor query(Uri uri, String[] projection, String selection, String[] selectionArgs, String sortOrder,
            CancellationSignal cancellationSignal) {
        return query(uri, projection, ContentResolver.sqlArguments(selection, selectionArgs, sortOrder), cancellationSignal);
    }

    public Cursor query(Uri uri, String[] projection, Bundle queryArgs, CancellationSignal cancellationSignal) {
        check(cancellationSignal);
        return mProvider.query(uri, projection, queryArgs, cancellationSignal);
    }

    private static void check(CancellationSignal signal) {
        if (signal != null) signal.throwIfCanceled();
    }

    public String getType(Uri url) {
        return mProvider.getType(url);
    }

    public String[] getStreamTypes(Uri url, String mimeTypeFilter) {
        return mProvider.getStreamTypes(url, mimeTypeFilter);
    }

    public final Uri canonicalize(Uri url) {
        return mProvider.canonicalize(url);
    }

    public final Uri uncanonicalize(Uri url) {
        return mProvider.uncanonicalize(url);
    }

    public boolean refresh(Uri url, Bundle extras, CancellationSignal cancellationSignal) {
        check(cancellationSignal);
        return mProvider.refresh(url, extras, cancellationSignal);
    }

    public Uri insert(Uri url, ContentValues initialValues) {
        return insert(url, initialValues, null);
    }

    public Uri insert(Uri url, ContentValues initialValues, Bundle extras) {
        return mProvider.insert(url, initialValues, extras);
    }

    public int bulkInsert(Uri url, ContentValues[] initialValues) {
        return mProvider.bulkInsert(url, initialValues);
    }

    public int delete(Uri url, String selection, String[] selectionArgs) {
        return delete(url, ContentResolver.sqlArguments(selection, selectionArgs, null));
    }

    public int delete(Uri url, Bundle extras) {
        return mProvider.delete(url, extras);
    }

    public int update(Uri url, ContentValues values, String selection, String[] selectionArgs) {
        return update(url, values, ContentResolver.sqlArguments(selection, selectionArgs, null));
    }

    public int update(Uri url, ContentValues values, Bundle extras) {
        return mProvider.update(url, values, extras);
    }

    public ParcelFileDescriptor openFile(Uri url, String mode) throws FileNotFoundException {
        return openFile(url, mode, null);
    }

    public ParcelFileDescriptor openFile(Uri url, String mode, CancellationSignal signal) throws FileNotFoundException {
        check(signal);
        return mProvider.openFile(url, mode, signal);
    }

    public AssetFileDescriptor openAssetFile(Uri url, String mode) throws FileNotFoundException {
        return openAssetFile(url, mode, null);
    }

    public AssetFileDescriptor openAssetFile(Uri url, String mode, CancellationSignal signal) throws FileNotFoundException {
        check(signal);
        return mProvider.openAssetFile(url, mode, signal);
    }

    public final AssetFileDescriptor openTypedAssetFile(Uri uri, String mimeTypeFilter, Bundle opts, CancellationSignal signal)
            throws FileNotFoundException {
        check(signal);
        return mProvider.openTypedAssetFile(uri, mimeTypeFilter, opts, signal);
    }

    public final AssetFileDescriptor openTypedAssetFileDescriptor(Uri uri, String mimeType, Bundle opts) throws FileNotFoundException {
        return openTypedAssetFile(uri, mimeType, opts, null);
    }

    public final AssetFileDescriptor openTypedAssetFileDescriptor(Uri uri, String mimeType, Bundle opts, CancellationSignal signal)
            throws FileNotFoundException {
        return openTypedAssetFile(uri, mimeType, opts, signal);
    }

    public Bundle call(String method, String arg, Bundle extras) {
        return call(mAuthority, method, arg, extras);
    }

    public Bundle call(String authority, String method, String arg, Bundle extras) {
        return mProvider.call(authority, method, arg, extras);
    }

    @Override
    public void close() {
        release();
    }

    /** Whether it was still open. */
    public boolean release() {
        return mClosed.compareAndSet(false, true);
    }

    /** The app's own provider itself; null for the runtime's, which run in another process on a device. */
    public ContentProvider getLocalContentProvider() {
        return mProvider instanceof BuiltInProvider ? null : mProvider;
    }
}
