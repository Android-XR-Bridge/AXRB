package android.database;

import android.net.Uri;

public class ContentObservable extends Observable<ContentObserver> {
    @Override
    public void registerObserver(ContentObserver observer) {
        super.registerObserver(observer);
    }

    @Deprecated
    public void dispatchChange(boolean selfChange) {
        dispatchChange(selfChange, null);
    }

    public void dispatchChange(boolean selfChange, Uri uri) {
        synchronized (mObservers) {
            for (ContentObserver o : mObservers) if (!selfChange || o.deliverSelfNotifications()) o.dispatchChange(selfChange, uri);
        }
    }

    @Deprecated
    public void notifyChange(boolean selfChange) {
        synchronized (mObservers) {
            for (ContentObserver o : mObservers) o.onChange(selfChange, (Uri) null);
        }
    }
}
