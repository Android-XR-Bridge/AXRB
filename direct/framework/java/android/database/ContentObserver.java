package android.database;

import android.net.Uri;
import android.os.Handler;
import java.util.Collection;
import java.util.Collections;

public abstract class ContentObserver {
    private final Handler mHandler;

    public ContentObserver(Handler handler) {
        mHandler = handler;
    }

    public boolean deliverSelfNotifications() {
        return false;
    }

    // An observer overrides one of these four; each calls the simpler one.

    public void onChange(boolean selfChange) {}

    public void onChange(boolean selfChange, Uri uri) {
        onChange(selfChange);
    }

    public void onChange(boolean selfChange, Uri uri, int flags) {
        onChange(selfChange, uri);
    }

    public void onChange(boolean selfChange, Collection<Uri> uris, int flags) {
        for (Uri uri : uris) onChange(selfChange, uri, flags);
    }

    @Deprecated
    public final void dispatchChange(boolean selfChange) {
        dispatchChange(selfChange, null);
    }

    public final void dispatchChange(boolean selfChange, Uri uri) {
        dispatchChange(selfChange, uri, 0);
    }

    public final void dispatchChange(boolean selfChange, Uri uri, int flags) {
        dispatchChange(selfChange, Collections.singletonList(uri), flags);
    }

    /** onChange on the Handler's thread, or now if there is none. */
    public final void dispatchChange(boolean selfChange, Collection<Uri> uris, int flags) {
        if (mHandler == null) {
            onChange(selfChange, uris, flags);
        } else {
            mHandler.post(() -> onChange(selfChange, uris, flags));
        }
    }
}
