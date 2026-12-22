package android.app;

import android.content.ComponentName;
import android.content.Context;
import android.content.Intent;
import android.content.IntentSender;
import android.os.Bundle;
import android.os.Handler;
import android.os.Looper;
import android.os.Parcel;
import android.os.Parcelable;
import android.os.Process;
import android.os.UserHandle;
import android.util.AndroidException;
import android.util.Log;
import java.util.ArrayList;
import java.util.Objects;

/**
 * A token for an action (start an activity, deliver a broadcast, start a
 * service) that is performed on send(). Tokens live in this process: equal
 * requests (same kind, request code and Intent.filterEquals-style match)
 * share one token, as on Android. Broadcasts are delivered to an explicit
 * BroadcastReceiver of this package by instantiating it; implicit broadcasts
 * go through Context.sendBroadcast.
 */
public final class PendingIntent implements Parcelable {
    private static final String TAG = "PendingIntent";

    public static final int FLAG_ONE_SHOT = 1 << 30;
    public static final int FLAG_NO_CREATE = 1 << 29;
    public static final int FLAG_CANCEL_CURRENT = 1 << 28;
    public static final int FLAG_UPDATE_CURRENT = 1 << 27;
    public static final int FLAG_IMMUTABLE = 1 << 26;
    public static final int FLAG_MUTABLE = 1 << 25;

    private static final int KIND_ACTIVITY = 1;
    private static final int KIND_BROADCAST = 2;
    private static final int KIND_SERVICE = 3;
    private static final int KIND_FOREGROUND_SERVICE = 4;

    private static final ArrayList<PendingIntent> sActive = new ArrayList<PendingIntent>();
    private static int sNextId = 1;

    public static final Parcelable.Creator<PendingIntent> CREATOR = new Parcelable.Creator<PendingIntent>() {
        public PendingIntent createFromParcel(Parcel in) {
            return byId(in.readInt());
        }

        public PendingIntent[] newArray(int size) {
            return new PendingIntent[size];
        }
    };

    public static class CanceledException extends AndroidException {
        public CanceledException() {}

        public CanceledException(String name) {
            super(name);
        }

        public CanceledException(Exception cause) {
            super(cause != null ? cause.toString() : null, cause);
        }
    }

    public interface OnFinished {
        void onSendFinished(PendingIntent pendingIntent, Intent intent, int resultCode, String resultData,
                Bundle resultExtras);
    }

    private final int mId;
    private final Context mContext;
    private final int mKind;
    private final int mRequestCode;
    private final int mFlags;
    private final Intent[] mIntents;
    private final Bundle mOptions;
    private volatile boolean mCanceled;
    private IntentSender mSender;

    private PendingIntent(int id, Context context, int kind, int requestCode, Intent[] intents, int flags,
            Bundle options) {
        mId = id;
        mContext = context;
        mKind = kind;
        mRequestCode = requestCode;
        mIntents = intents;
        mFlags = flags;
        mOptions = options;
    }

    public static PendingIntent getActivity(Context context, int requestCode, Intent intent, int flags) {
        return getActivity(context, requestCode, intent, flags, null);
    }

    public static PendingIntent getActivity(Context context, int requestCode, Intent intent, int flags,
            Bundle options) {
        return obtain(context, KIND_ACTIVITY, requestCode, new Intent[] {intent}, flags, options);
    }

    public static PendingIntent getActivities(Context context, int requestCode, Intent[] intents, int flags) {
        return getActivities(context, requestCode, intents, flags, null);
    }

    public static PendingIntent getActivities(Context context, int requestCode, Intent[] intents, int flags,
            Bundle options) {
        if (intents == null || intents.length == 0) throw new IllegalArgumentException("no intents");
        return obtain(context, KIND_ACTIVITY, requestCode, intents.clone(), flags, options);
    }

    public static PendingIntent getBroadcast(Context context, int requestCode, Intent intent, int flags) {
        return obtain(context, KIND_BROADCAST, requestCode, new Intent[] {intent}, flags, null);
    }

    public static PendingIntent getService(Context context, int requestCode, Intent intent, int flags) {
        return obtain(context, KIND_SERVICE, requestCode, new Intent[] {intent}, flags, null);
    }

    public static PendingIntent getForegroundService(Context context, int requestCode, Intent intent, int flags) {
        return obtain(context, KIND_FOREGROUND_SERVICE, requestCode, new Intent[] {intent}, flags, null);
    }

    private static PendingIntent obtain(Context context, int kind, int requestCode, Intent[] intents, int flags,
            Bundle options) {
        if (context == null) throw new NullPointerException("context == null");
        for (Intent i : intents) {
            if (i == null) throw new NullPointerException("intent == null");
        }
        Context app = context.getApplicationContext() != null ? context.getApplicationContext() : context;
        Intent[] copies = new Intent[intents.length];
        for (int i = 0; i < intents.length; i++) copies[i] = new Intent(intents[i]);
        synchronized (sActive) {
            PendingIntent existing = null;
            for (PendingIntent p : sActive) {
                if (p.mKind == kind && p.mRequestCode == requestCode
                        && filterEquals(p.mIntents[p.mIntents.length - 1], copies[copies.length - 1])) {
                    existing = p;
                    break;
                }
            }
            if (existing != null) {
                if ((flags & FLAG_CANCEL_CURRENT) != 0) {
                    existing.mCanceled = true;
                    sActive.remove(existing);
                } else {
                    if ((flags & FLAG_UPDATE_CURRENT) != 0) {
                        for (int i = 0; i < existing.mIntents.length && i < copies.length; i++) {
                            existing.mIntents[i].replaceExtras(copies[i]);
                        }
                    }
                    return existing;
                }
            }
            if ((flags & FLAG_NO_CREATE) != 0) return null;
            PendingIntent p = new PendingIntent(sNextId++, app, kind, requestCode, copies, flags, options);
            sActive.add(p);
            return p;
        }
    }

    private static PendingIntent byId(int id) {
        synchronized (sActive) {
            for (PendingIntent p : sActive) if (p.mId == id) return p;
        }
        return null;
    }

    /** Intent.filterEquals: action, data, type, identifier, package, component and categories. */
    private static boolean filterEquals(Intent a, Intent b) {
        return Objects.equals(a.getAction(), b.getAction())
                && Objects.equals(a.getData(), b.getData())
                && Objects.equals(a.getType(), b.getType())
                && Objects.equals(a.getIdentifier(), b.getIdentifier())
                && Objects.equals(a.getPackage(), b.getPackage())
                && Objects.equals(a.getComponent(), b.getComponent())
                && Objects.equals(a.getCategories(), b.getCategories());
    }

    public void cancel() {
        mCanceled = true;
        synchronized (sActive) {
            sActive.remove(this);
        }
    }

    boolean isCanceled() {
        return mCanceled;
    }

    public void send() throws CanceledException {
        send(null, 0, null, null, null, null, null);
    }

    public void send(int code) throws CanceledException {
        send(null, code, null, null, null, null, null);
    }

    public void send(Context context, int code, Intent intent) throws CanceledException {
        send(context, code, intent, null, null, null, null);
    }

    public void send(Bundle options) throws CanceledException {
        send(null, 0, null, null, null, null, options);
    }

    public void send(int code, OnFinished onFinished, Handler handler) throws CanceledException {
        send(null, code, null, onFinished, handler, null, null);
    }

    public void send(Context context, int code, Intent intent, OnFinished onFinished, Handler handler)
            throws CanceledException {
        send(context, code, intent, onFinished, handler, null, null);
    }

    public void send(Context context, int code, Intent intent, OnFinished onFinished, Handler handler,
            String requiredPermission) throws CanceledException {
        send(context, code, intent, onFinished, handler, requiredPermission, null);
    }

    public void send(Context context, int code, Intent intent, final OnFinished onFinished, Handler handler,
            String requiredPermission, Bundle options) throws CanceledException {
        if (mCanceled) throw new CanceledException("PendingIntent was canceled");
        if ((mFlags & FLAG_ONE_SHOT) != 0) cancel();

        Intent[] intents = new Intent[mIntents.length];
        for (int i = 0; i < mIntents.length; i++) intents[i] = new Intent(mIntents[i]);
        // A fill-in intent may add extras (and, on a mutable token, unset fields; extras only here).
        Intent last = intents[intents.length - 1];
        if (intent != null && (mFlags & FLAG_IMMUTABLE) == 0 && intent.getExtras() != null) {
            last.putExtras(intent);
        }

        switch (mKind) {
            case KIND_ACTIVITY:
                for (Intent i : intents) {
                    i.addFlags(Intent.FLAG_ACTIVITY_NEW_TASK);
                    mContext.startActivity(i);
                }
                break;
            case KIND_BROADCAST:
                deliverBroadcast(last);
                break;
            default:
                if (mContext.startService(last) == null) {
                    Log.w(TAG, "no service for " + last);
                }
                break;
        }

        if (onFinished != null) {
            final Intent sent = last;
            final int resultCode = code;
            Runnable r = new Runnable() {
                public void run() {
                    onFinished.onSendFinished(PendingIntent.this, sent, resultCode, null, null);
                }
            };
            if (handler != null) {
                handler.post(r);
            } else {
                r.run();
            }
        }
    }

    private void deliverBroadcast(final Intent intent) {
        ComponentName c = intent.getComponent();
        if (c == null || !c.getPackageName().equals(mContext.getPackageName())) {
            mContext.sendBroadcast(intent);
            return;
        }
        final android.content.BroadcastReceiver receiver;
        try {
            Class<?> cls = mContext.getClassLoader().loadClass(c.getClassName());
            receiver = (android.content.BroadcastReceiver) cls.getDeclaredConstructor().newInstance();
        } catch (ReflectiveOperationException | ClassCastException e) {
            Log.w(TAG, "cannot instantiate receiver " + c.getClassName(), e);
            return;
        }
        new Handler(Looper.getMainLooper()).post(new Runnable() {
            public void run() {
                receiver.onReceive(mContext, intent);
            }
        });
    }

    public IntentSender getIntentSender() {
        synchronized (this) {
            if (mSender == null) mSender = new IntentSender(this);
            return mSender;
        }
    }

    public String getCreatorPackage() {
        return mContext.getPackageName();
    }

    @Deprecated
    public String getTargetPackage() {
        return getCreatorPackage();
    }

    public int getCreatorUid() {
        return Process.myUid();
    }

    public UserHandle getCreatorUserHandle() {
        return Process.myUserHandle();
    }

    public boolean isImmutable() {
        return (mFlags & FLAG_IMMUTABLE) != 0;
    }

    public boolean isActivity() {
        return mKind == KIND_ACTIVITY;
    }

    public boolean isBroadcast() {
        return mKind == KIND_BROADCAST;
    }

    public boolean isService() {
        return mKind == KIND_SERVICE;
    }

    public boolean isForegroundService() {
        return mKind == KIND_FOREGROUND_SERVICE;
    }

    public int describeContents() {
        return 0;
    }

    /** Only the token id is written; it resolves to the same object in this process. */
    public void writeToParcel(Parcel out, int flags) {
        out.writeInt(mId);
    }

    public static void writePendingIntentOrNullToParcel(PendingIntent sender, Parcel out) {
        out.writeInt(sender != null ? sender.mId : 0);
    }

    public static PendingIntent readPendingIntentOrNullFromParcel(Parcel in) {
        int id = in.readInt();
        return id != 0 ? byId(id) : null;
    }

    @Override
    public String toString() {
        return "PendingIntent{" + Integer.toHexString(System.identityHashCode(this)) + ": " + mIntents[mIntents.length - 1]
                + (mCanceled ? " canceled" : "") + "}";
    }
}
