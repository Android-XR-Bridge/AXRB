package com.axrb.runtime;

import android.database.ContentObserver;
import android.net.Uri;
import android.util.Log;
import java.util.ArrayList;
import java.util.Collection;
import java.util.IdentityHashMap;
import java.util.List;
import java.util.Map;
import java.util.Objects;
import java.util.concurrent.CopyOnWriteArrayList;
import java.util.concurrent.LinkedBlockingQueue;
import java.util.concurrent.ThreadPoolExecutor;
import java.util.concurrent.TimeUnit;

/**
 * Who watches which content: URIs, and the news of their changes. Android has
 * this in the system's content service; there is one application here, so its
 * own observers are all there are.
 */
public final class ContentObservers {
    /** As ContentResolver.NOTIFY_SKIP_NOTIFY_FOR_DESCENDANTS. */
    private static final int SKIP_DESCENDANTS = 2;

    private static final class Entry {
        final List<String> path;
        final boolean descendants;
        final ContentObserver observer;
        volatile boolean active = true;

        Entry(Uri uri, boolean descendants, ContentObserver observer) {
            this.path = path(uri);
            this.descendants = descendants;
            this.observer = observer;
        }

        boolean watches(List<String> changed, int flags) {
            final int common = Math.min(path.size(), changed.size());
            // From the end: that is where they differ.
            for (int i = common - 1; i >= 0; i--) if (!Objects.equals(path.get(i), changed.get(i))) return false;
            // What contains the observed one changed, or this itself. The skipped ones expect a more exact URI to follow.
            if (path.size() >= changed.size()) return !descendants || (flags & SKIP_DESCENDANTS) == 0;
            return descendants;
        }
    }

    private static final CopyOnWriteArrayList<Entry> sEntries = new CopyOnWriteArrayList<>();

    // Observers without a Handler are called on a binder thread, whoever makes the change.
    private static final ThreadPoolExecutor sBinder = new ThreadPoolExecutor(1, 1, 10, TimeUnit.SECONDS, new LinkedBlockingQueue<>(), r -> {
        final Thread t = new Thread(r, "Binder:content");
        t.setDaemon(true);
        return t;
    });

    static {
        sBinder.allowCoreThreadTimeOut(true);
    }

    private ContentObservers() {}

    /** The authority, without the "user@" it can begin with, and the path's segments. */
    private static List<String> path(Uri uri) {
        final List<String> path = new ArrayList<>();
        final String authority = uri.getAuthority();
        path.add(authority == null ? null : authority.substring(authority.lastIndexOf('@') + 1));
        path.addAll(uri.getPathSegments());
        return path;
    }

    public static void register(Uri uri, boolean descendants, ContentObserver observer) {
        sEntries.add(new Entry(uri, descendants, Objects.requireNonNull(observer, "observer")));
    }

    /** Ends all registrations of `observer`; what its Handler has already is still delivered. */
    public static void unregister(ContentObserver observer) {
        Objects.requireNonNull(observer, "observer");
        for (Entry e : sEntries) {
            if (e.observer != observer) continue;
            e.active = false;
            sEntries.remove(e);
        }
    }

    /** `by`: the observer that made the change itself, or null. */
    public static void changed(Collection<Uri> uris, ContentObserver by, int flags) {
        if (sEntries.isEmpty()) return;
        final Map<ContentObserver, List<Uri>> news = new IdentityHashMap<>();
        final List<Entry> entries = new ArrayList<>();
        for (Uri uri : uris) {
            if (uri == null) continue;
            final List<String> path = path(uri);
            for (Entry e : sEntries) {
                if (!e.watches(path, flags) || (e.observer == by && !by.deliverSelfNotifications())) continue;
                news.computeIfAbsent(e.observer, o -> {
                    entries.add(e);
                    return new ArrayList<>();
                }).add(uri);
            }
        }
        for (Entry e : entries) {
            sBinder.execute(() -> {
                if (!e.active) return;
                try {
                    e.observer.dispatchChange(e.observer == by, news.get(e.observer), flags);
                } catch (RuntimeException x) {  // on Android, too, that ends the call and not the application
                    Log.w("ContentObservers", "Uncaught exception of " + e.observer, x);
                }
            });
        }
    }
}
