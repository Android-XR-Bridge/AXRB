package android.os;

/**
 * Sends messages to a Handler, which may belong to another component: its
 * binder, handed over by a service or in a Parcel, makes another Messenger
 * to the same Handler. All of them are in this process.
 */
public final class Messenger implements Parcelable {
    /** What the Messengers of one Handler have in common, see {@link Handler#messengerTarget}. */
    static final class Target extends Binder {
        private final Handler mHandler;

        Target(Handler handler) {
            super("android.os.IMessenger");
            mHandler = handler;
        }
    }

    public static final Parcelable.Creator<Messenger> CREATOR = new Parcelable.Creator<Messenger>() {
        @Override
        public Messenger createFromParcel(Parcel in) {
            return readMessengerOrNullFromParcel(in);
        }

        @Override
        public Messenger[] newArray(int size) {
            return new Messenger[size];
        }
    };

    private final IBinder mTarget;

    public Messenger(Handler target) {
        mTarget = target.messengerTarget();
    }

    /** `target` is what getBinder() of another Messenger gave. */
    public Messenger(IBinder target) {
        mTarget = target;
    }

    public void send(Message message) throws RemoteException {
        if (mTarget != null && !(mTarget instanceof Target)) throw new RemoteException("the binder is not one of a Messenger");
        ((Target) mTarget).mHandler.sendMessage(message);
    }

    public IBinder getBinder() {
        return mTarget;
    }

    @Override
    public int describeContents() {
        return 0;
    }

    @Override
    public void writeToParcel(Parcel out, int flags) {
        out.writeStrongBinder(mTarget);
    }

    public static void writeMessengerOrNullToParcel(Messenger messenger, Parcel out) {
        out.writeStrongBinder(messenger != null ? messenger.mTarget : null);
    }

    public static Messenger readMessengerOrNullFromParcel(Parcel in) {
        final IBinder target = in.readStrongBinder();
        return target != null ? new Messenger(target) : null;
    }

    @Override
    public boolean equals(Object other) {
        return other instanceof Messenger && ((Messenger) other).mTarget.equals(mTarget);
    }

    @Override
    public int hashCode() {
        return mTarget.hashCode();
    }
}
