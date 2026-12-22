package android.os;

import java.util.Arrays;

/** A set of uids (each with an optional package name) that work is attributed to. */
public class WorkSource implements Parcelable {
    public static final Parcelable.Creator<WorkSource> CREATOR = new Parcelable.Creator<WorkSource>() {
        public WorkSource createFromParcel(Parcel in) {
            WorkSource ws = new WorkSource();
            int n = in.readInt();
            for (int i = 0; i < n; i++) {
                int uid = in.readInt();
                ws.add(uid, in.readString());
            }
            return ws;
        }

        public WorkSource[] newArray(int size) {
            return new WorkSource[size];
        }
    };

    private int mNum;
    private int[] mUids = new int[0];
    private String[] mNames = new String[0];

    public WorkSource() {}

    public WorkSource(WorkSource orig) {
        set(orig);
    }

    public int size() {
        return mNum;
    }

    @Deprecated
    public int get(int index) {
        return getUid(index);
    }

    public int getUid(int index) {
        if (index < 0 || index >= mNum) throw new ArrayIndexOutOfBoundsException(index);
        return mUids[index];
    }

    public String getPackageName(int index) {
        if (index < 0 || index >= mNum) throw new ArrayIndexOutOfBoundsException(index);
        return mNames[index];
    }

    public void clear() {
        mNum = 0;
    }

    public void set(WorkSource other) {
        if (other == null) {
            mNum = 0;
            return;
        }
        mNum = other.mNum;
        mUids = Arrays.copyOf(other.mUids, other.mNum);
        mNames = Arrays.copyOf(other.mNames, other.mNum);
    }

    public boolean isEmpty() {
        return mNum == 0;
    }

    public boolean diff(WorkSource other) {
        return !equals(other);
    }

    private int indexOf(int uid, String name) {
        for (int i = 0; i < mNum; i++) {
            if (mUids[i] == uid && (name == null ? mNames[i] == null : name.equals(mNames[i]))) return i;
        }
        return -1;
    }

    private boolean add(int uid, String name) {
        if (indexOf(uid, name) >= 0) return false;
        if (mNum == mUids.length) {
            int n = Math.max(4, mNum * 2);
            mUids = Arrays.copyOf(mUids, n);
            mNames = Arrays.copyOf(mNames, n);
        }
        mUids[mNum] = uid;
        mNames[mNum] = name;
        mNum++;
        return true;
    }

    public boolean add(WorkSource other) {
        if (other == null) return false;
        boolean changed = false;
        for (int i = 0; i < other.mNum; i++) changed |= add(other.mUids[i], other.mNames[i]);
        return changed;
    }

    public boolean remove(WorkSource other) {
        if (other == null) return false;
        boolean changed = false;
        for (int i = 0; i < other.mNum; i++) {
            int at = indexOf(other.mUids[i], other.mNames[i]);
            if (at < 0) continue;
            System.arraycopy(mUids, at + 1, mUids, at, mNum - at - 1);
            System.arraycopy(mNames, at + 1, mNames, at, mNum - at - 1);
            mNum--;
            changed = true;
        }
        return changed;
    }

    @Override
    public boolean equals(Object o) {
        if (!(o instanceof WorkSource)) return false;
        WorkSource other = (WorkSource) o;
        if (other.mNum != mNum) return false;
        for (int i = 0; i < mNum; i++) {
            if (other.indexOf(mUids[i], mNames[i]) < 0) return false;
        }
        return true;
    }

    @Override
    public int hashCode() {
        int h = 0;
        for (int i = 0; i < mNum; i++) h += mUids[i] * 31 + (mNames[i] != null ? mNames[i].hashCode() : 0);
        return h;
    }

    public int describeContents() {
        return 0;
    }

    public void writeToParcel(Parcel dest, int flags) {
        dest.writeInt(mNum);
        for (int i = 0; i < mNum; i++) {
            dest.writeInt(mUids[i]);
            dest.writeString(mNames[i]);
        }
    }

    @Override
    public String toString() {
        StringBuilder sb = new StringBuilder("WorkSource{");
        for (int i = 0; i < mNum; i++) {
            if (i > 0) sb.append(", ");
            sb.append(mUids[i]);
            if (mNames[i] != null) sb.append(' ').append(mNames[i]);
        }
        return sb.append('}').toString();
    }
}
