package axrb.test.platform;

import static axrb.test.platform.MainActivity.fails;
import static axrb.test.platform.MainActivity.same;

import android.content.Intent;
import android.os.BadParcelableException;
import android.os.Binder;
import android.os.Bundle;
import android.os.IBinder;
import android.os.IInterface;
import android.os.Parcel;
import android.os.Parcelable;
import android.os.PersistableBundle;
import android.util.Size;
import android.util.SizeF;
import android.util.SparseArray;
import java.util.ArrayList;
import java.util.Arrays;
import java.util.HashMap;
import java.util.List;
import java.util.TreeMap;

/** The getters of Bundle, Intent and Parcel that take the class of what they return, and what else a Parcel has to give back. */
public final class TypedGetters {
    private static final ClassLoader LOADER = TypedGetters.class.getClassLoader();

    private TypedGetters() {}

    public static final class Note implements Parcelable {
        public static final Creator<Note> CREATOR = new Creator<Note>() {
            @Override
            public Note createFromParcel(Parcel in) {
                return new Note(in.readString());
            }

            @Override
            public Note[] newArray(int size) {
                return new Note[size];
            }
        };

        final String text;

        Note(String text) {
            this.text = text;
        }

        @Override
        public int describeContents() {
            return 0;
        }

        @Override
        public void writeToParcel(Parcel out, int flags) {
            out.writeString(text);
        }

        @Override
        public boolean equals(Object o) {
            return o instanceof Note && ((Note) o).text.equals(text);
        }

        @Override
        public int hashCode() {
            return text.hashCode();
        }

        @Override
        public String toString() {
            return text;
        }
    }

    private static final Note A = new Note("a"), B = new Note("b");

    static void run() {
        final Bundle bundle = new Bundle();
        bundle.putParcelableArray("array", new Parcelable[] {A, null, B});
        bundle.putParcelableArray("notes", new Note[] {A});
        bundle.putParcelableArrayList("list", new ArrayList<>(Arrays.asList(A, B)));
        final SparseArray<Note> sparse = new SparseArray<>();
        sparse.put(7, B);
        bundle.putSparseParcelableArray("sparse", sparse);
        bundle(bundle);
        final Bundle read = sent(p -> p.writeBundle(bundle)).readBundle(LOADER);
        bundle(read);

        final Intent intent = new Intent().putExtras(bundle);
        final Note[] notes = intent.getParcelableArrayExtra("array", Note.class);
        same(Arrays.toString(notes), "[a, null, b]");
        same(intent.getParcelableArrayListExtra("list", Note.class), Arrays.asList(A, B));
        same(new Intent().getParcelableArrayExtra("array", Note.class), null);
        same(new Intent().getParcelableArrayListExtra("list", Note.class), null);
        parcel();
    }

    private static void bundle(Bundle b) {
        final Note[] array = b.getParcelableArray("array", Note.class), notes = b.getParcelableArray("notes", Note.class);
        same(Arrays.toString(array) + Arrays.toString(notes), "[a, null, b][a]");
        same(b.getParcelableArray("array", Note.class) == array, true);  // the one in the bundle, not a copy each time
        final ArrayList<Note> list = b.getParcelableArrayList("list", Note.class);
        same(list, Arrays.asList(A, B));
        final SparseArray<Note> sparse = b.getSparseParcelableArray("sparse", Note.class);
        same(sparse.size() + " " + sparse.get(7), "1 b");
        same(b.getParcelableArray("array", Intent.class), null);
        same(b.getParcelableArrayList("array", Note.class), null);
        same(b.getParcelableArray("missing", Note.class), null);
        same(b.getSparseParcelableArray("list", Note.class), null);
    }

    private interface Writes {
        void to(Parcel p);
    }

    private static Parcel sent(Writes writes) {
        final Parcel p = Parcel.obtain();
        writes.to(p);
        p.setDataPosition(0);
        return p;
    }

    private static void parcel() {
        final List<Note> notes = Arrays.asList(A, null, B);
        final Note[] array = sent(p -> p.writeParcelableArray(notes.toArray(new Note[0]), 0)).readParcelableArray(LOADER, Note.class);
        same(Arrays.asList(array), notes);
        fails(BadParcelableException.class, () -> sent(p -> p.writeParcelable(A, 0)).readParcelable(LOADER, Intent.class));
        same(sent(p -> p.writeSerializable("text")).readSerializable(LOADER, String.class), "text");
        fails(BadParcelableException.class, () -> sent(p -> p.writeSerializable("text")).readSerializable(LOADER, Integer.class));
        same(sent(p -> p.writeList(notes)).readArrayList(LOADER, Note.class), notes);
        fails(BadParcelableException.class, () -> sent(p -> p.writeList(notes)).readArrayList(LOADER, String.class));
        final ArrayList<Object> more = new ArrayList<>(Arrays.asList("first"));
        sent(p -> p.writeList(notes)).readList(more, LOADER, Note.class);
        same(more, Arrays.asList("first", A, null, B));
        final HashMap<String, Integer> map = new HashMap<>();
        map.put("one", 1);
        map.put("two", 2);
        same(sent(p -> p.writeMap(map)).readHashMap(LOADER, String.class, Integer.class), map);
        final TreeMap<String, Integer> tree = new TreeMap<>();
        sent(p -> p.writeMap(map)).readMap(tree, LOADER, String.class, Integer.class);
        same(tree.toString(), "{one=1, two=2}");
        final SparseArray<Object> sparse = new SparseArray<>();
        sparse.put(3, A);
        same(sent(p -> p.writeSparseArray(sparse)).readSparseArray(LOADER, Note.class).get(3), A);

        same(sent(p -> p.writeParcelableList(notes, 0)).readParcelableList(new ArrayList<>(Arrays.asList(B)), LOADER), notes);
        same(sent(p -> p.writeParcelableList(notes, 0)).readParcelableList(new ArrayList<>(), LOADER, Note.class), notes);
        same(sent(p -> p.writeParcelableList(null, 0)).readParcelableList(new ArrayList<>(notes), LOADER), new ArrayList<>());
        same(sent(p -> p.writeParcelableCreator(A)).readParcelableCreator(LOADER, Note.class), Note.CREATOR);
        same(Arrays.asList(sent(p -> p.writeArray(new Object[] {1, "x", null})).readArray(LOADER)), Arrays.asList(1, "x", null));
        same(sent(p -> p.writeArray(new Object[] {"x"})).readArray(LOADER, String.class) instanceof String[], true);
        final Note[] typed = new Note[3];
        sent(p -> p.writeTypedArray(notes.toArray(new Note[0]), 0)).readTypedArray(typed, Note.CREATOR);
        same(Arrays.asList(typed), notes);
        final SparseArray<Note> typedSparse = new SparseArray<>();
        typedSparse.put(-1, A);
        same(sent(p -> p.writeTypedSparseArray(typedSparse, 0)).createTypedSparseArray(Note.CREATOR).get(-1), A);
        same(sent(p -> p.writeTypedSparseArray(null, 0)).createTypedSparseArray(Note.CREATOR), null);

        final IBinder binder = new Binder();
        final IInterface service = () -> binder;
        same(sent(p -> p.writeStrongInterface(service)).readStrongBinder() == binder, true);
        same(sent(p -> p.writeBinderList(Arrays.asList(binder, null))).createBinderArrayList(), Arrays.asList(binder, null));
        same(sent(p -> p.writeBinderArray(new IBinder[] {binder})).createBinderArray()[0] == binder, true);
        same(sent(p -> p.writeSize(new Size(3, 4))).readSize(), new Size(3, 4));
        same(sent(p -> p.writeSizeF(new SizeF(3.5f, 4))).readSizeF(), new SizeF(3.5f, 4));
        final PersistableBundle settings = new PersistableBundle();
        settings.putInt("level", 3);
        same(sent(p -> p.writePersistableBundle(settings)).readPersistableBundle().getInt("level"), 3);
        same(sent(p -> p.writePersistableBundle(null)).readPersistableBundle(LOADER), null);
        final char[] chars = new char[2];
        final double[] doubles = new double[1];
        final Parcel p = sent(q -> {
            q.writeCharArray(new char[] {'a', 'b'});
            q.writeDoubleArray(new double[] {0.5});
            q.writeBlob(new byte[] {1, 2, 3}, 1, 2);
            q.writeInt(9);
        });
        p.readCharArray(chars);
        p.readDoubleArray(doubles);
        same(new String(chars) + doubles[0] + Arrays.toString(p.readBlob()), "ab0.5[2, 3]");
        same(p.readInt(), 9);
    }
}
