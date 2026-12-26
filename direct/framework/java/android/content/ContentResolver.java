package android.content;

import android.content.res.Resources;
import android.net.Uri;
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
        String authority = uri.getAuthority();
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
            android.content.res.AssetFileDescriptor fd = provider.openAssetFile(uri, "r");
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
        return provider.openAssetFile(uri, mode);
    }

    public final android.content.res.AssetFileDescriptor openAssetFileDescriptor(Uri uri, String mode,
            android.os.CancellationSignal cancellationSignal) throws FileNotFoundException {
        return openAssetFileDescriptor(uri, mode);
    }

    public final android.os.ParcelFileDescriptor openFileDescriptor(Uri uri, String mode) throws FileNotFoundException {
        final android.content.res.AssetFileDescriptor afd = openAssetFileDescriptor(uri, mode);
        if (afd == null) return null;
        if (afd.getDeclaredLength() < 0) return afd.getParcelFileDescriptor();
        throw new FileNotFoundException("Not a whole file");
    }

    public final android.os.ParcelFileDescriptor openFileDescriptor(Uri uri, String mode,
            android.os.CancellationSignal cancellationSignal) throws FileNotFoundException {
        return openFileDescriptor(uri, mode);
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
            return new FileOutputStream(fd.getFileDescriptor());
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

    public final android.database.Cursor query(Uri uri, String[] projection, String selection,
            String[] selectionArgs, String sortOrder) {
        ContentProvider provider = localProvider(uri);
        return provider != null ? provider.query(uri, projection, selection, selectionArgs, sortOrder) : null;
    }

    public final android.database.Cursor query(Uri uri, String[] projection, String selection,
            String[] selectionArgs, String sortOrder, android.os.CancellationSignal cancellationSignal) {
        return query(uri, projection, selection, selectionArgs, sortOrder);
    }

    public final android.database.Cursor query(Uri uri, String[] projection, android.os.Bundle queryArgs,
            android.os.CancellationSignal cancellationSignal) {
        return query(uri, projection, null, null, null);
    }

    public final Uri insert(Uri url, ContentValues values) {
        ContentProvider provider = localProvider(url);
        if (provider != null) return provider.insert(url, values);
        throw new IllegalArgumentException("Unknown URL " + url);
    }

    public final int update(Uri uri, ContentValues values, String where, String[] selectionArgs) {
        ContentProvider provider = localProvider(uri);
        if (provider != null) return provider.update(uri, values, where, selectionArgs);
        throw new IllegalArgumentException("Unknown URI " + uri);
    }

    public final int delete(Uri url, String where, String[] selectionArgs) {
        ContentProvider provider = localProvider(url);
        if (provider != null) return provider.delete(url, where, selectionArgs);
        throw new IllegalArgumentException("Unknown URL " + url);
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

    public final android.os.Bundle call(Uri uri, String method, String arg, android.os.Bundle extras) {
        ContentProvider provider = localProvider(uri);
        if (provider == null) throw new IllegalArgumentException("Unknown URI " + uri);
        return provider.call(uri.getAuthority(), method, arg, extras);
    }

    public void takePersistableUriPermission(Uri uri, int modeFlags) {
        throw new SecurityException("No persistable permission grants found for " + uri);
    }
}
