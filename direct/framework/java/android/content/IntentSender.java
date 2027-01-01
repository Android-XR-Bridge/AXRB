package android.content;

import android.app.PendingIntent;
import android.os.Bundle;
import android.os.Handler;
import android.os.Parcel;
import android.os.Parcelable;
import android.os.UserHandle;
import android.util.AndroidException;

/** The sending side of a PendingIntent. */
public class IntentSender implements Parcelable {
    public static final Parcelable.Creator<IntentSender> CREATOR = new Parcelable.Creator<IntentSender>() {
        public IntentSender createFromParcel(Parcel in) {
            PendingIntent p = PendingIntent.readPendingIntentOrNullFromParcel(in);
            return p != null ? p.getIntentSender() : null;
        }

        public IntentSender[] newArray(int size) {
            return new IntentSender[size];
        }
    };

    public static class SendIntentException extends AndroidException {
        public SendIntentException() {}

        public SendIntentException(String name) {
            super(name);
        }

        public SendIntentException(Exception cause) {
            super(cause != null ? cause.toString() : null, cause);
        }
    }

    public interface OnFinished {
        void onSendFinished(IntentSender intentSender, Intent intent, int resultCode, String resultData,
                Bundle resultExtras);
    }

    private final PendingIntent mTarget;

    /** Created by {@link PendingIntent#getIntentSender()}. */
    public IntentSender(PendingIntent target) {
        mTarget = target;
    }

    public void sendIntent(Context context, int code, Intent intent, OnFinished onFinished, Handler handler)
            throws SendIntentException {
        sendIntent(context, code, intent, onFinished, handler, null);
    }

    public void sendIntent(Context context, int code, Intent intent, final OnFinished onFinished, Handler handler,
            String requiredPermission) throws SendIntentException {
        PendingIntent.OnFinished relay = null;
        if (onFinished != null) {
            relay = new PendingIntent.OnFinished() {
                public void onSendFinished(PendingIntent pi, Intent sent, int resultCode, String resultData,
                        Bundle resultExtras) {
                    onFinished.onSendFinished(IntentSender.this, sent, resultCode, resultData, resultExtras);
                }
            };
        }
        try {
            mTarget.send(context, code, intent, relay, handler, requiredPermission);
        } catch (PendingIntent.CanceledException e) {
            throw new SendIntentException(e);
        }
    }

    @Deprecated
    public String getTargetPackage() {
        return mTarget.getCreatorPackage();
    }

    public String getCreatorPackage() {
        return mTarget.getCreatorPackage();
    }

    public int getCreatorUid() {
        return mTarget.getCreatorUid();
    }

    public UserHandle getCreatorUserHandle() {
        return mTarget.getCreatorUserHandle();
    }

    @Override
    public boolean equals(Object o) {
        return o instanceof IntentSender && ((IntentSender) o).mTarget == mTarget;
    }

    @Override
    public int hashCode() {
        return mTarget.hashCode();
    }

    public int describeContents() {
        return 0;
    }

    public void writeToParcel(Parcel out, int flags) {
        PendingIntent.writePendingIntentOrNullToParcel(mTarget, out);
    }

    @Override
    public String toString() {
        return "IntentSender{" + mTarget + "}";
    }
}
