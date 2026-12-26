package android.content;

import android.content.pm.ProviderInfo;
import android.content.res.AssetFileDescriptor;
import android.content.res.Configuration;
import android.database.Cursor;
import android.net.Uri;
import android.os.Bundle;
import android.os.CancellationSignal;
import android.os.ParcelFileDescriptor;
import java.io.FileNotFoundException;

/**
 * A provider of the app's own manifest. Each runs in the app's process (there
 * is only one) and is reached through ContentResolver by its authorities.
 */
public abstract class ContentProvider implements ComponentCallbacks2 {
    private Context mContext;
    private String[] mAuthorities;
    private String mReadPermission;
    private String mWritePermission;
    private boolean mExported;

    public ContentProvider() {}

    public void attachInfo(Context context, ProviderInfo info) {
        if (mContext != null) return;
        mContext = context;
        if (info != null) {
            mAuthorities = info.authority != null ? info.authority.split(";") : new String[0];
            mReadPermission = info.readPermission;
            mWritePermission = info.writePermission;
            mExported = info.exported;
            for (String authority : mAuthorities) ContentResolver.installLocalProvider(authority, this);
        }
        onCreate();
    }

    public final Context getContext() {
        return mContext;
    }

    public final Context requireContext() {
        if (mContext == null) throw new IllegalStateException("Cannot find context from the provider.");
        return mContext;
    }

    public final String getCallingPackage() {
        return mContext != null ? mContext.getPackageName() : null;
    }

    public final String getReadPermission() {
        return mReadPermission;
    }

    public final String getWritePermission() {
        return mWritePermission;
    }

    protected final void setReadPermission(String permission) {
        mReadPermission = permission;
    }

    protected final void setWritePermission(String permission) {
        mWritePermission = permission;
    }

    public abstract boolean onCreate();

    public abstract Cursor query(Uri uri, String[] projection, String selection, String[] selectionArgs,
            String sortOrder);

    public Cursor query(Uri uri, String[] projection, String selection, String[] selectionArgs, String sortOrder,
            CancellationSignal cancellationSignal) {
        return query(uri, projection, selection, selectionArgs, sortOrder);
    }

    public Cursor query(Uri uri, String[] projection, Bundle queryArgs, CancellationSignal cancellationSignal) {
        String selection = queryArgs != null ? queryArgs.getString(ContentResolver.QUERY_ARG_SQL_SELECTION) : null;
        String[] args = queryArgs != null ? queryArgs.getStringArray(ContentResolver.QUERY_ARG_SQL_SELECTION_ARGS) : null;
        String sort = queryArgs != null ? queryArgs.getString(ContentResolver.QUERY_ARG_SQL_SORT_ORDER) : null;
        return query(uri, projection, selection, args, sort, cancellationSignal);
    }

    public abstract String getType(Uri uri);

    public abstract Uri insert(Uri uri, ContentValues values);

    public Uri insert(Uri uri, ContentValues values, Bundle extras) {
        return insert(uri, values);
    }

    public int bulkInsert(Uri uri, ContentValues[] values) {
        int n = 0;
        for (ContentValues v : values) {
            insert(uri, v);
            ++n;
        }
        return n;
    }

    public abstract int delete(Uri uri, String selection, String[] selectionArgs);

    public int delete(Uri uri, Bundle extras) {
        if (extras == null) return delete(uri, null, null);
        return delete(uri, extras.getString(ContentResolver.QUERY_ARG_SQL_SELECTION),
                extras.getStringArray(ContentResolver.QUERY_ARG_SQL_SELECTION_ARGS));
    }

    public abstract int update(Uri uri, ContentValues values, String selection, String[] selectionArgs);

    public int update(Uri uri, ContentValues values, Bundle extras) {
        if (extras == null) return update(uri, values, null, null);
        return update(uri, values, extras.getString(ContentResolver.QUERY_ARG_SQL_SELECTION),
                extras.getStringArray(ContentResolver.QUERY_ARG_SQL_SELECTION_ARGS));
    }

    public Uri canonicalize(Uri url) {
        return null;
    }

    public Uri uncanonicalize(Uri url) {
        return url;
    }

    public boolean refresh(Uri uri, Bundle extras, CancellationSignal cancellationSignal) {
        return false;
    }

    public String[] getStreamTypes(Uri uri, String mimeTypeFilter) {
        return null;
    }

    public Bundle call(String method, String arg, Bundle extras) {
        return null;
    }

    public Bundle call(String authority, String method, String arg, Bundle extras) {
        return call(method, arg, extras);
    }

    public ParcelFileDescriptor openFile(Uri uri, String mode) throws FileNotFoundException {
        throw new FileNotFoundException("No files supported by provider at " + uri);
    }

    public ParcelFileDescriptor openFile(Uri uri, String mode, CancellationSignal signal) throws FileNotFoundException {
        return openFile(uri, mode);
    }

    public AssetFileDescriptor openAssetFile(Uri uri, String mode) throws FileNotFoundException {
        ParcelFileDescriptor fd = openFile(uri, mode);
        return fd != null ? new AssetFileDescriptor(fd, 0, AssetFileDescriptor.UNKNOWN_LENGTH) : null;
    }

    public AssetFileDescriptor openAssetFile(Uri uri, String mode, CancellationSignal signal)
            throws FileNotFoundException {
        return openAssetFile(uri, mode);
    }

    public AssetFileDescriptor openTypedAssetFile(Uri uri, String mimeTypeFilter, Bundle opts) throws FileNotFoundException {
        if (!"*/*".equals(mimeTypeFilter)) {
            final String type = getType(uri);
            if (type == null || !ClipDescription.compareMimeTypes(type, mimeTypeFilter)) {
                throw new FileNotFoundException("Can't open " + uri + " as type " + mimeTypeFilter);
            }
        }
        return openAssetFile(uri, "r");
    }

    public AssetFileDescriptor openTypedAssetFile(Uri uri, String mimeTypeFilter, Bundle opts, CancellationSignal signal)
            throws FileNotFoundException {
        return openTypedAssetFile(uri, mimeTypeFilter, opts);
    }

    public void shutdown() {}

    @Override
    public void onConfigurationChanged(Configuration newConfig) {}

    @Override
    public void onLowMemory() {}

    @Override
    public void onTrimMemory(int level) {}
}
