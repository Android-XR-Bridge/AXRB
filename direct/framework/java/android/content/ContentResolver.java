package android.content;

import android.content.res.Resources;
import android.net.Uri;
import android.os.Bundle;
import java.io.File;
import java.io.FileInputStream;
import java.io.FileNotFoundException;
import java.io.FileOutputStream;
import java.io.InputStream;
import java.io.OutputStream;
import java.util.List;

/**
 * Content access by URI: file: and android.resource: URIs of the application,
 * the app's own content providers and the runtime's (axrb.providers). Other
 * content: URIs are not found, as when no provider matches on Android.
 */
public abstract class ContentResolver {
    public static final String SCHEME_CONTENT = "content";
    public static final String SCHEME_ANDROID_RESOURCE = "android.resource";
    public static final String SCHEME_FILE = "file";
    public static final String CURSOR_ITEM_BASE_TYPE = "vnd.android.cursor.item";
    public static final String CURSOR_DIR_BASE_TYPE = "vnd.android.cursor.dir";
    public static final String ANY_CURSOR_ITEM_TYPE = "vnd.android.cursor.item/*";
    public static final int NOTIFY_SYNC_TO_NETWORK = 1;
    public static final int NOTIFY_SKIP_NOTIFY_FOR_DESCENDANTS = 2;
    public static final int NOTIFY_INSERT = 4;
    public static final int NOTIFY_UPDATE = 8;
    public static final int NOTIFY_DELETE = 16;
    public static final String QUERY_ARG_SQL_SELECTION = "android:query-arg-sql-selection";
    public static final String QUERY_ARG_SQL_SELECTION_ARGS = "android:query-arg-sql-selection-args";
    public static final String QUERY_ARG_SQL_SORT_ORDER = "android:query-arg-sql-sort-order";

    // The app's own providers by authority (ContentProvider.attachInfo).
    private static final java.util.concurrent.ConcurrentHashMap<String, ContentProvider> sLocalProviders =
            new java.util.concurrent.ConcurrentHashMap<>();

    static {
        // The runtime's own, from its active modules.
        for (String name : System.getProperty("axrb.providers", "").split(",")) {
            if (name.isEmpty()) continue;
            try {
                com.axrb.runtime.BuiltInProvider provider =
                        (com.axrb.runtime.BuiltInProvider) Class.forName(name).getDeclaredConstructor().newInstance();
                for (String authority : provider.authorities()) sLocalProviders.put(authority, provider);
            } catch (ReflectiveOperationException e) {
                android.util.Log.e("ContentResolver", "no built-in provider " + name, e);
            }
        }
    }

    static void installLocalProvider(String authority, ContentProvider provider) {
        sLocalProviders.putIfAbsent(authority, provider);
    }

    private static ContentProvider localProvider(Uri uri) {
        if (uri == null || !SCHEME_CONTENT.equals(uri.getScheme()) || uri.getAuthority() == null) return null;
        return localProvider(uri.getAuthority());
    }

    private static ContentProvider localProvider(String authority) {
        if (authority == null) return null;
        int at = authority.lastIndexOf('@');  // userId@authority
        return sLocalProviders.get(at >= 0 ? authority.substring(at + 1) : authority);
    }

    private final Context mContext;

    public ContentResolver(Context context) {
        mContext = context;
    }

    public final String getType(Uri url) {
        ContentProvider provider = localProvider(url);
        return provider != null ? provider.getType(url) : null;
    }

    public final InputStream openInputStream(Uri uri) throws FileNotFoundException {
        String scheme = uri.getScheme();
        if (SCHEME_ANDROID_RESOURCE.equals(scheme)) {
            int id = resourceId(uri);
            try {
                return mContext.getResources().openRawResource(id);
            } catch (Resources.NotFoundException e) {
                throw new FileNotFoundException("Resource does not exist: " + uri);
            }
        }
        if (SCHEME_FILE.equals(scheme)) return new FileInputStream(new File(uri.getPath()));
        ContentProvider provider = localProvider(uri);
        if (provider != null) {
            android.content.res.AssetFileDescriptor fd = openAssetFileDescriptor(uri, "r");
            if (fd == null) throw new FileNotFoundException("No file for " + uri);
            try {
                return fd.createInputStream();
            } catch (java.io.IOException e) {
                throw new FileNotFoundException(e.toString());
            }
        }
        throw new FileNotFoundException("No content provider: " + uri);
    }

    public final android.content.res.AssetFileDescriptor openAssetFileDescriptor(Uri uri, String mode)
            throws FileNotFoundException {
        return openAssetFileDescriptor(uri, mode, null);
    }

    public final android.content.res.AssetFileDescriptor openAssetFileDescriptor(Uri uri, String mode,
            android.os.CancellationSignal cancellationSignal) throws FileNotFoundException {
        final String scheme = uri.getScheme();
        if (SCHEME_ANDROID_RESOURCE.equals(scheme)) {
            if (!"r".equals(mode)) throw new FileNotFoundException("Can't write resources: " + uri);
            try {
                return mContext.getResources().openRawResourceFd(resourceId(uri));
            } catch (Resources.NotFoundException e) {
                throw new FileNotFoundException("Resource does not exist: " + uri);
            }
        }
        if (SCHEME_FILE.equals(scheme)) {
            return new android.content.res.AssetFileDescriptor(android.os.ParcelFileDescriptor.open(new File(uri.getPath()),
                    android.os.ParcelFileDescriptor.parseMode(mode)), 0, -1);
        }
        final ContentProvider provider = localProvider(uri);
        if (provider == null) throw new FileNotFoundException("No content provider: " + uri);
        if (cancellationSignal != null) cancellationSignal.throwIfCanceled();
        if ("r".equals(mode)) return provider.openTypedAssetFile(uri, "*/*", null, cancellationSignal);
        return provider.openAssetFile(uri, mode, cancellationSignal);
    }

    public final android.content.res.AssetFileDescriptor openTypedAssetFile(Uri uri, String mimeTypeFilter, Bundle opts,
            android.os.CancellationSignal signal) throws FileNotFoundException {
        return openTypedAssetFileDescriptor(uri, mimeTypeFilter, opts, signal);
    }

    public final android.content.res.AssetFileDescriptor openTypedAssetFileDescriptor(Uri uri, String mimeType, Bundle opts)
            throws FileNotFoundException {
        return openTypedAssetFileDescriptor(uri, mimeType, opts, null);
    }

    public final android.content.res.AssetFileDescriptor openTypedAssetFileDescriptor(Uri uri, String mimeType, Bundle opts,
            android.os.CancellationSignal cancellationSignal) throws FileNotFoundException {
        final ContentProvider provider = localProvider(uri);
        if (provider == null) throw new FileNotFoundException("No content provider: " + uri);
        if (cancellationSignal != null) cancellationSignal.throwIfCanceled();
        return provider.openTypedAssetFile(uri, mimeType, opts, cancellationSignal);
    }

    public final android.os.ParcelFileDescriptor openFileDescriptor(Uri uri, String mode) throws FileNotFoundException {
        return openFileDescriptor(uri, mode, null);
    }

    public final android.os.ParcelFileDescriptor openFileDescriptor(Uri uri, String mode,
            android.os.CancellationSignal cancellationSignal) throws FileNotFoundException {
        final android.content.res.AssetFileDescriptor afd = openAssetFileDescriptor(uri, mode, cancellationSignal);
        if (afd == null) return null;
        if (afd.getDeclaredLength() < 0) return afd.getParcelFileDescriptor();
        throw new FileNotFoundException("Not a whole file");
    }

    public final OutputStream openOutputStream(Uri uri) throws FileNotFoundException {
        return openOutputStream(uri, "w");
    }

    public final OutputStream openOutputStream(Uri uri, String mode) throws FileNotFoundException {
        if (SCHEME_FILE.equals(uri.getScheme())) {
            return new FileOutputStream(new File(uri.getPath()), mode.contains("a"));
        }
        ContentProvider provider = localProvider(uri);
        if (provider != null) {
            android.os.ParcelFileDescriptor fd = provider.openFile(uri, mode);
            if (fd == null) throw new FileNotFoundException("No file for " + uri);
            return new android.os.ParcelFileDescriptor.AutoCloseOutputStream(fd);
        }
        throw new FileNotFoundException("No content provider: " + uri);
    }

    private int resourceId(Uri uri) throws FileNotFoundException {
        String authority = uri.getAuthority();
        if (authority == null || authority.length() == 0) throw new FileNotFoundException("No authority: " + uri);
        List<String> path = uri.getPathSegments();
        Resources r = mContext.getResources();
        if (path.size() == 1) {
            try {
                return Integer.parseInt(path.get(0));
            } catch (NumberFormatException e) {
                throw new FileNotFoundException("Single path segment is not a resource ID: " + uri);
            }
        }
        if (path.size() == 2) {
            int id = r.getIdentifier(path.get(1), path.get(0), authority);
            if (id == 0) throw new FileNotFoundException("No resource found for: " + uri);
            return id;
        }
        throw new FileNotFoundException("More than two path segments: " + uri);
    }

    /** What the provider's methods with a Bundle get for these; null if there is nothing. */
    static Bundle sqlArguments(String selection, String[] selectionArgs, String sortOrder) {
        if (selection == null && selectionArgs == null && sortOrder == null) return null;
        final Bundle args = new Bundle();
        if (selection != null) args.putString(QUERY_ARG_SQL_SELECTION, selection);
        if (selectionArgs != null) args.putStringArray(QUERY_ARG_SQL_SELECTION_ARGS, selectionArgs);
        if (sortOrder != null) args.putString(QUERY_ARG_SQL_SORT_ORDER, sortOrder);
        return args;
    }

    public final android.database.Cursor query(Uri uri, String[] projection, String selection,
            String[] selectionArgs, String sortOrder) {
        return query(uri, projection, selection, selectionArgs, sortOrder, null);
    }

    public final android.database.Cursor query(Uri uri, String[] projection, String selection,
            String[] selectionArgs, String sortOrder, android.os.CancellationSignal cancellationSignal) {
        return query(uri, projection, sqlArguments(selection, selectionArgs, sortOrder), cancellationSignal);
    }

    public final android.database.Cursor query(Uri uri, String[] projection, Bundle queryArgs,
            android.os.CancellationSignal cancellationSignal) {
        ContentProvider provider = localProvider(uri);
        if (provider == null) return null;
        if (cancellationSignal != null) cancellationSignal.throwIfCanceled();
        return provider.query(uri, projection, queryArgs, cancellationSignal);
    }

    private static ContentProvider provider(Uri uri, String unknown) {
        final ContentProvider provider = localProvider(uri);
        if (provider == null) throw new IllegalArgumentException(unknown + uri);
        return provider;
    }

    public final Uri insert(Uri url, ContentValues values) {
        return insert(url, values, null);
    }

    public final Uri insert(Uri url, ContentValues values, Bundle extras) {
        return provider(url, "Unknown URL ").insert(url, values, extras);
    }

    public final int bulkInsert(Uri url, ContentValues[] values) {
        return provider(url, "Unknown URL ").bulkInsert(url, values);
    }

    public final int update(Uri uri, ContentValues values, String where, String[] selectionArgs) {
        return update(uri, values, sqlArguments(where, selectionArgs, null));
    }

    public final int update(Uri uri, ContentValues values, Bundle extras) {
        return provider(uri, "Unknown URI ").update(uri, values, extras);
    }

    public final int delete(Uri url, String where, String[] selectionArgs) {
        return delete(url, sqlArguments(where, selectionArgs, null));
    }

    public final int delete(Uri url, Bundle extras) {
        return provider(url, "Unknown URL ").delete(url, extras);
    }

    public String[] getStreamTypes(Uri url, String mimeTypeFilter) {
        final ContentProvider provider = localProvider(url);
        return provider != null ? provider.getStreamTypes(url, mimeTypeFilter) : null;
    }

    public final Uri canonicalize(Uri url) {
        final ContentProvider provider = localProvider(url);
        return provider != null ? provider.canonicalize(url) : null;
    }

    public final Uri uncanonicalize(Uri url) {
        final ContentProvider provider = localProvider(url);
        return provider != null ? provider.uncanonicalize(url) : null;
    }

    public final boolean refresh(Uri url, Bundle extras, android.os.CancellationSignal cancellationSignal) {
        final ContentProvider provider = localProvider(url);
        if (provider == null) return false;
        if (cancellationSignal != null) cancellationSignal.throwIfCanceled();
        return provider.refresh(url, extras, cancellationSignal);
    }

    /** Null if there is no such provider. Stable or not makes no difference: all providers run in the app's process. */
    public final ContentProviderClient acquireContentProviderClient(Uri uri) {
        final ContentProvider provider = localProvider(java.util.Objects.requireNonNull(uri, "uri"));
        return provider != null ? new ContentProviderClient(provider, uri.getAuthority()) : null;
    }

    public final ContentProviderClient acquireContentProviderClient(String name) {
        final ContentProvider provider = localProvider(java.util.Objects.requireNonNull(name, "name"));
        return provider != null ? new ContentProviderClient(provider, name) : null;
    }

    public final ContentProviderClient acquireUnstableContentProviderClient(Uri uri) {
        return acquireContentProviderClient(uri);
    }

    public final ContentProviderClient acquireUnstableContentProviderClient(String name) {
        return acquireContentProviderClient(name);
    }

    public final void registerContentObserver(Uri uri, boolean notifyForDescendants,
            android.database.ContentObserver observer) {
        // Android refuses null. Here it is the constant of a class that the framework does not have (ApiStubs).
        if (uri == null) android.util.Log.w("ContentResolver", "nothing to observe: the URI is null");
        else com.axrb.runtime.ContentObservers.register(uri, notifyForDescendants, observer);
    }

    public final void unregisterContentObserver(android.database.ContentObserver observer) {
        com.axrb.runtime.ContentObservers.unregister(observer);
    }

    public void notifyChange(Uri uri, android.database.ContentObserver observer) {
        notifyChange(uri, observer, NOTIFY_SYNC_TO_NETWORK);
    }

    @Deprecated
    public void notifyChange(Uri uri, android.database.ContentObserver observer, boolean syncToNetwork) {
        notifyChange(uri, observer, syncToNetwork ? NOTIFY_SYNC_TO_NETWORK : 0);
    }

    public void notifyChange(Uri uri, android.database.ContentObserver observer, int flags) {
        notifyChange(java.util.Collections.singletonList(uri), observer, flags);
    }

    public void notifyChange(java.util.Collection<Uri> uris, android.database.ContentObserver observer, int flags) {
        com.axrb.runtime.ContentObservers.changed(uris, observer, flags);
    }

    public final Bundle call(Uri uri, String method, String arg, Bundle extras) {
        return call(uri.getAuthority(), method, arg, extras);
    }

    public final Bundle call(String authority, String method, String arg, Bundle extras) {
        java.util.Objects.requireNonNull(authority, "authority");
        final ContentProvider provider = localProvider(authority);
        if (provider == null) throw new IllegalArgumentException("Unknown authority " + authority);
        return provider.call(authority, method, arg, extras);
    }

    public void takePersistableUriPermission(Uri uri, int modeFlags) {
        throw new SecurityException("No persistable permission grants found for " + uri);
    }
}
