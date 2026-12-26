package axrb.test.platform;

import static axrb.test.platform.MainActivity.fails;
import static axrb.test.platform.MainActivity.same;

import android.content.Context;
import android.content.Intent;
import android.net.Uri;
import android.os.BadParcelableException;
import android.os.Bundle;
import android.os.Parcel;
import android.os.Parcelable;
import android.os.PersistableBundle;
import android.util.SparseArray;
import java.util.ArrayList;
import java.util.Arrays;

/** Bundles that hold Parcelables of the application, copied and sent through a Parcel. */
final class Bundles {
    private Bundles() {}

    /** Not public, as most of these are. */
    static final class Own implements Parcelable {
        final String name;

        Own(String name) {
            this.name = name;
        }

        @Override
        public int describeContents() {
            return 0;
        }

        @Override
        public void writeToParcel(Parcel out, int flags) {
            out.writeString(name);
        }

        @Override
        public String toString() {
            return "Own " + name;
        }

        public static final Creator<Own> CREATOR = new Creator<Own>() {
            @Override
            public Own createFromParcel(Parcel in) {
                return new Own(in.readString());
            }

            @Override
            public Own[] newArray(int size) {
                return new Own[size];
            }
        };
    }

    private static Parcel read(Parcel p) {
        p.setDataPosition(0);
        return p;
    }

    /** All that `b` holds, as text. */
    private static String text(Bundle b) {
        final Bundle inner = b.getBundle("inner");
        final SparseArray<Own> sparse = b.getSparseParcelableArray("sparse");
        return b.getParcelable("own") + " " + b.getParcelableArrayList("list") + " " + Arrays.toString(b.getParcelableArray("array")) + " "
                + (inner == null ? null : inner.getParcelable("own")) + " " + (sparse == null ? null : sparse.get(7)) + " " + b.getParcelable("uri") + " "
                + Arrays.toString(b.getIntArray("ints")) + " " + b.getString("text");
    }

    static void run(Context context) throws Exception {
        final Bundle b = new Bundle(), inner = new Bundle();
        final Own own = new Own("a");
        inner.putParcelable("own", new Own("b"));
        b.putParcelable("own", own);
        b.putParcelableArrayList("list", new ArrayList<>(Arrays.asList(new Own("c"), new Own("d"))));
        b.putParcelableArray("array", new Parcelable[] {new Own("e"), Uri.parse("x:y")});
        b.putBundle("inner", inner);
        final SparseArray<Own> sparse = new SparseArray<>();
        sparse.put(7, new Own("f"));
        b.putSparseParcelableArray("sparse", sparse);
        b.putParcelable("uri", Uri.parse("x:y"));
        b.putIntArray("ints", new int[] {1, 2});
        b.putString("text", "text");
        final String all = "Own a [Own c, Own d] [Own e, x:y] Own b Own f x:y [1, 2] text";
        same(text(b), all);

        // A copy has containers of its own and shares the rest.
        final Bundle copy = b.deepCopy();
        same(text(copy), all);
        same(copy.getParcelable("own") == own, true);
        inner.putParcelable("own", null);
        b.getIntArray("ints")[0] = 9;
        b.getParcelableArrayList("list").clear();
        b.getParcelableArray("array")[0] = null;
        same(text(copy), all);
        final PersistableBundle kept = new PersistableBundle(), keptInner = new PersistableBundle();
        keptInner.putInt("i", 1);
        kept.putPersistableBundle("inner", keptInner);
        final PersistableBundle keptCopy = kept.deepCopy();
        keptInner.putInt("i", 2);
        same(keptCopy.getPersistableBundle("inner").getInt("i"), 1);
        same(new Bundle().deepCopy().isEmpty(), true);

        // Through a Parcel, with and without the class loader.
        final ClassLoader loader = context.getClassLoader();
        final Parcel p = Parcel.obtain();
        p.writeBundle(copy);
        same(text(read(p).readBundle(loader)), all);
        final Bundle later = read(p).readBundle();
        later.setClassLoader(loader);
        same(text(later), all);
        final Parcel q = Parcel.obtain();
        q.writeParcelable(copy, 0);
        final Bundle again = read(q).readParcelable(loader);
        same(text(again), all);
        final Parcel t = Parcel.obtain();
        t.writeTypedObject(copy, 0);
        t.writeInt(7);
        same(text(read(t).readTypedObject(Bundle.CREATOR)) + t.readInt(), all + 7);
        final Parcel i = Parcel.obtain();
        new Intent("x").putExtra("own", own).putExtras(copy).writeToParcel(i, 0);
        final Intent intent = Intent.CREATOR.createFromParcel(read(i));
        intent.setExtrasClassLoader(loader);
        same(intent.getParcelableExtra("own") + " " + text(intent.getExtras()), "Own a " + all);

        // The class of the loader that the reader names, also when another one's was read before.
        final ClassLoader other = new dalvik.system.PathClassLoader(context.getPackageCodePath(), ClassLoader.getSystemClassLoader());
        final Parcel o = Parcel.obtain();
        o.writeParcelable(own, 0);
        same(read(o).readParcelable(loader).getClass(), Own.class);
        final Object theirs = read(o).readParcelable(other);
        same(theirs + " " + (theirs.getClass() == other.loadClass(Own.class.getName())) + " " + (theirs.getClass() == Own.class), "Own a true false");
        same(read(o).readParcelable(loader).getClass(), Own.class);
        final Parcel none = Parcel.obtain();
        none.writeString("axrb.test.platform.NoSuchClass");
        fails(BadParcelableException.class, () -> read(none).readParcelable(loader));
    }
}
