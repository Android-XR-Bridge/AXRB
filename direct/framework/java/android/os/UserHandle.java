package android.os;

public final class UserHandle {
    public static final UserHandle OWNER = new UserHandle(0);
    /** The uids of a user are one block of this many. */
    private static final int PER_USER_RANGE = 100000;
    private final int handle;

    private UserHandle(int h) {
        handle = h;
    }

    public static UserHandle getUserHandleForUid(int uid) {
        final int user = uid / PER_USER_RANGE;
        return user == 0 ? OWNER : new UserHandle(user);
    }

    public int getIdentifier() {
        return handle;
    }

    @Override
    public String toString() {
        return "UserHandle{" + handle + "}";
    }
}
