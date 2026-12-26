package android.os;

public final class UserHandle implements Parcelable {
    public static final UserHandle OWNER = new UserHandle(0);
    private static final int NONE = -10000;

    private final int handle;

    private UserHandle(int h) {
        handle = h;
    }

    public UserHandle(Parcel in) {
        handle = in.readInt();
    }

    public int getIdentifier() {
        return handle;
    }

    @Override
    public String toString() {
        return "UserHandle{" + handle + "}";
    }

    public static final Parcelable.Creator<UserHandle> CREATOR = new Parcelable.Creator<UserHandle>() {
        @Override
        public UserHandle createFromParcel(Parcel in) {
            return new UserHandle(in);
        }

        @Override
        public UserHandle[] newArray(int size) {
            return new UserHandle[size];
        }
    };

    @Override
    public int describeContents() {
        return 0;
    }

    @Override
    public void writeToParcel(Parcel out, int flags) {
        out.writeInt(handle);
    }

    /** For a user that may be null. */
    public static void writeToParcel(UserHandle h, Parcel out) {
        out.writeInt(h != null ? h.handle : NONE);
    }

    /** What writeToParcel(UserHandle, Parcel) wrote. */
    public static UserHandle readFromParcel(Parcel in) {
        final int h = in.readInt();
        return h != NONE ? new UserHandle(h) : null;
    }

    @Override
    public boolean equals(Object obj) {
        return obj instanceof UserHandle && ((UserHandle) obj).handle == handle;
    }

    @Override
    public int hashCode() {
        return handle;
    }
}
