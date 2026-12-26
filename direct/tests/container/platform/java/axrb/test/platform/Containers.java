package axrb.test.platform;

import static axrb.test.platform.MainActivity.fails;
import static axrb.test.platform.MainActivity.same;

import android.util.ArrayMap;
import android.util.ArraySet;
import android.util.LongSparseArray;
import android.util.MutableBoolean;
import android.util.MutableByte;
import android.util.MutableChar;
import android.util.MutableDouble;
import android.util.MutableFloat;
import android.util.MutableInt;
import android.util.MutableLong;
import android.util.MutableShort;
import android.util.SparseArray;
import android.util.SparseBooleanArray;
import java.util.ArrayList;
import java.util.Arrays;
import java.util.Collection;
import java.util.Collections;
import java.util.ConcurrentModificationException;
import java.util.HashMap;
import java.util.Iterator;
import java.util.List;
import java.util.Map;
import java.util.NoSuchElementException;
import java.util.Objects;
import java.util.Random;
import java.util.Set;

/** The containers of android.util, by what their documentation promises. */
final class Containers {
    private Containers() {}

    static void run() throws Exception {
        map();
        views();
        changes();
        set();
        others();
        for (int seed = 0; seed < 40; seed++) randomMap(seed);
        for (int seed = 0; seed < 40; seed++) randomSet(seed);
    }

    /** A key with a hash of its own choice. */
    private static final class Key {
        final String name;
        final int hash;

        Key(String name, int hash) {
            this.name = name;
            this.hash = hash;
        }

        @Override
        public boolean equals(Object o) {
            return o instanceof Key && ((Key) o).name.equals(name);
        }

        @Override
        public int hashCode() {
            return hash;
        }

        @Override
        public String toString() {
            return name;
        }
    }

    private static ArrayMap<Object, Object> mapOf(Object... pairs) {
        final ArrayMap<Object, Object> m = new ArrayMap<>();
        for (int i = 0; i < pairs.length; i += 2) m.put(pairs[i], pairs[i + 1]);
        return m;
    }

    private static void map() {
        final ArrayMap<String, Object> m = new ArrayMap<>();
        same(m.isEmpty() && m.size() == 0 && m.get("a") == null && !m.containsKey("a") && m.remove("a") == null, true);
        same(m.toString(), "{}");
        same(m.put("a", 1), null);
        same(m.put("a", 2), 1);
        same(m.put("b", null), null);
        same(m.put(null, "null"), null);
        same(m.size() + " " + m.get("a") + " " + m.get("b") + " " + m.get(null), "3 2 null null");
        same(m.containsKey("b") && m.containsKey(null) && !m.containsKey("c") && m.containsValue(null) && m.containsValue(2) && !m.containsValue(1), true);
        same(m.remove(null), "null");
        same(m.toString(), "{a=2, b=null}");
        // In the order of the keys' hash codes, null as 0; those with the same one as they came.
        final Key first = new Key("first", 7), second = new Key("second", 7), third = new Key("third", 7);
        final ArrayMap<Object, Object> o = mapOf(5, "5", second, "2.", 1, "1", null, "null", first, "1.", -3, "-3", third, "3.", Integer.MIN_VALUE, "min", 9, "9");
        same(o.toString(), "{-2147483648=min, -3=-3, null=null, 1=1, 5=5, second=2., first=1., third=3., 9=9}");
        same(o.indexOfKey(first) + " " + o.indexOfKey(null) + " " + o.indexOfValue("9") + " " + o.indexOfValue("none"), "6 2 8 -1");
        same(o.indexOfKey(new Key("none", 7)) + " " + o.indexOfKey(4), "-9 -5");
        same(o.keyAt(7) + " " + o.valueAt(7), "third 3.");
        same(o.setValueAt(0, null), "min");
        same(o.indexOfValue(null), 0);
        same(o.removeAt(5), "2.");
        same(o.indexOfKey(second) < 0 && o.keyAt(5) == first && o.size() == 8, true);
        for (int index : new int[] {8, 100, -1}) {
            fails(ArrayIndexOutOfBoundsException.class, () -> o.keyAt(index));
            fails(ArrayIndexOutOfBoundsException.class, () -> o.valueAt(index));
            fails(ArrayIndexOutOfBoundsException.class, () -> o.setValueAt(index, ""));
            fails(ArrayIndexOutOfBoundsException.class, () -> o.removeAt(index));
        }
        // Copies, and equality with other maps.
        final ArrayMap<Object, Object> copy = new ArrayMap<>(o);
        same(copy, o);
        same(copy.toString(), o.toString());
        same(o.equals(new HashMap<>(o)) && new HashMap<>(o).equals(o), true);
        same(o.hashCode(), new HashMap<>(o).hashCode());
        copy.put(1, "other");
        same(copy.equals(o) || o.get(1) != "1", false);
        same(new ArrayMap<>(100).isEmpty() && new ArrayMap<>((ArrayMap<Object, Object>) null).isEmpty(), true);
        copy.ensureCapacity(50);
        copy.putAll((Map<Object, Object>) new HashMap<Object, Object>(Collections.singletonMap("k", "v")));
        copy.putAll(mapOf(1, "again", null, "n"));
        same(copy.size() + " " + copy.get("k") + " " + copy.get(1) + " " + copy.get(null), "9 v again n");
        copy.clear();
        same(copy.isEmpty() && copy.indexOfKey(1) == ~0, true);
        o.clear();
        o.put("map", o);
        same(o.toString(), "{map=(this Map)}");
    }

    private static void views() {
        final ArrayMap<Object, Object> m = mapOf(1, "a", 2, "b", 3, "c", 4, "a", 5, "e");
        final Set<Object> keys = m.keySet();
        final Collection<Object> values = m.values();
        final Set<Map.Entry<Object, Object>> entries = m.entrySet();
        same(keys + " " + values + " " + entries, "[1, 2, 3, 4, 5] [a, b, c, a, e] [1=a, 2=b, 3=c, 4=a, 5=e]");
        same(keys.equals(new HashMap<>(m).keySet()) && entries.equals(new HashMap<>(m).entrySet()) && keys.hashCode() == 15, true);
        same(Arrays.toString(keys.toArray()) + Arrays.toString(values.toArray(new String[0])), "[1, 2, 3, 4, 5][a, b, c, a, e]");
        same(keys.contains(3) && !keys.contains(6) && values.contains("c") && entries.contains(Collections.singletonMap(2, "b").entrySet().iterator().next()), true);
        same(m.containsAll(Arrays.asList(1, 5)) && !m.containsAll(Arrays.asList(1, 6)), true);
        // What is taken from a view is gone from the map.
        same(keys.remove(3) && !keys.remove(3) && values.remove("a") && !values.remove("none"), true);
        same(m.toString(), "{2=b, 4=a, 5=e}");
        for (Map.Entry<Object, Object> e : entries) e.setValue(e.getKey() + "!");
        same(m.toString(), "{2=2!, 4=4!, 5=5!}");
        // Unlike Android's these entries may be kept.
        final List<Map.Entry<Object, Object>> kept = new ArrayList<>(entries);
        same(kept.toString(), "[2=2!, 4=4!, 5=5!]");
        final Iterator<Object> i = keys.iterator();
        fails(IllegalStateException.class, i::remove);
        i.next();
        i.next();
        i.remove();
        fails(IllegalStateException.class, i::remove);
        same(i.next(), 5);
        same(i.hasNext(), false);
        fails(NoSuchElementException.class, i::next);
        same(m.toString(), "{2=2!, 5=5!}");
        m.put(5, "live");
        same(kept.get(2).getValue(), "live");
        fails(UnsupportedOperationException.class, () -> keys.add(1));
        fails(UnsupportedOperationException.class, () -> values.add(1));
        entries.addAll(mapOf(7, "7", 8, "8").entrySet());
        same(m.retainAll(Arrays.asList(5, 7, 8)) && !m.retainAll(Arrays.asList(5, 7, 8)) && m.removeAll(Arrays.asList(8, 9)) && !m.removeAll(Arrays.asList(8, 9)), true);
        same(m.toString(), "{5=live, 7=7}");
        final StringBuilder seen = new StringBuilder();
        m.forEach((k, v) -> seen.append(k).append(v));
        m.replaceAll((k, v) -> v + "" + k);
        same(seen + " " + m, "5live77 {5=live5, 7=77}");
        same(m.putIfAbsent(5, "x") + " " + m.putIfAbsent(6, "x") + " " + m.computeIfAbsent(8, k -> "y") + " " + m.getOrDefault(9, "z"), "live5 null y z");
        values.clear();
        same(m.isEmpty() && keys.isEmpty() && entries.isEmpty(), true);
    }

    /** Changes at a bad moment are reported, not hidden (as far as they are noticed). */
    private static void changes() {
        final ArrayMap<Object, Object> m = mapOf(1, 1, 2, 2, 3, 3);
        fails(ConcurrentModificationException.class, () -> m.forEach((k, v) -> m.remove(k)));
        final Object meddler = new Object() {
            @Override
            public int hashCode() {
                return 2;
            }

            @Override
            public boolean equals(Object o) {
                m.remove(3);
                return false;
            }
        };
        m.put(2, 2);
        m.put(3, 3);
        fails(ConcurrentModificationException.class, () -> m.put(meddler, 0));
    }

    private static void set() {
        final ArraySet<Object> s = new ArraySet<>();
        same(s.isEmpty() && !s.contains(1) && !s.remove(1) && !s.iterator().hasNext(), true);
        same(s.add(5) && s.add(null) && s.add(-1) && s.add(3) && !s.add(5) && !s.add(null), true);
        same(s.toString() + s.size(), "{-1, null, 3, 5}4");
        same(s.indexOf(3) + " " + s.valueAt(1) + " " + s.indexOf(4) + " " + s.contains(null), "2 null -4 true");
        same(s.removeAt(1), null);
        same(s.remove(-1) && !s.contains(null), true);
        same(s.equals(new java.util.HashSet<>(Arrays.asList(3, 5))) && s.hashCode() == 8, true);
        for (int index : new int[] {2, 100, -1}) {
            fails(ArrayIndexOutOfBoundsException.class, () -> s.valueAt(index));
            fails(ArrayIndexOutOfBoundsException.class, () -> s.removeAt(index));
        }
        same(new ArraySet<>(s) + "" + new ArraySet<>(Arrays.asList(3, 1, 3)) + new ArraySet<>(new Integer[] {9, 8}) + new ArraySet<>(50), "{3, 5}{1, 3}{8, 9}{}");
        same(new ArraySet<>((ArraySet<Object>) null).size() + new ArraySet<>((Collection<Object>) null).size() + new ArraySet<>((Object[]) null).size(), 0);
        s.addAll(new ArraySet<>(Arrays.asList(5, 6, 7)));
        same(s.addAll(Arrays.asList(1, 2)) && !s.addAll(Arrays.asList(1, 2)), true);
        s.ensureCapacity(100);
        same(Arrays.toString(s.toArray()) + Arrays.toString(s.toArray(new Integer[0])), "[1, 2, 3, 5, 6, 7][1, 2, 3, 5, 6, 7]");
        same(s.removeIf(v -> (Integer) v % 2 == 0) && !s.removeIf(v -> (Integer) v % 2 == 0), true);
        same(s.removeAll(new ArraySet<>(Arrays.asList(1, 2))) && !s.removeAll(Arrays.asList(1, 2)) && s.containsAll(Arrays.asList(3, 7)), true);
        same(s.retainAll(Arrays.asList(5, 7)) && !s.retainAll(Arrays.asList(5, 7)), true);
        for (Iterator<Object> i = s.iterator(); i.hasNext();) if (i.next().equals(5)) i.remove();
        same(s.toString(), "{7}");
        s.clear();
        s.add(s.getClass());
        same(s.size(), 1);
    }

    private static void others() {
        same(new MutableInt(5).value + new MutableLong(6).value + new MutableShort((short) 7).value + new MutableByte((byte) 8).value, 26L);
        same(new MutableFloat(1.5f).value + new MutableDouble(2.5).value, 4.0);
        same(new MutableChar('x').value + "" + new MutableBoolean(true).value, "xtrue");
        final SparseArray<String> a = new SparseArray<>(), b = new SparseArray<>();
        a.put(1, "one");
        a.put(2, null);
        b.put(2, null);
        b.put(1, new String("one"));
        b.put(3, "three");
        same(a.contentEquals(b), false);
        b.remove(3);
        same(a.contentEquals(b) && a.contentHashCode() == b.contentHashCode() && !a.equals(b) && !a.contentEquals(null), true);
        b.put(1, "two");
        same(a.contentEquals(b), false);
        final LongSparseArray<Object> l = new LongSparseArray<>();
        same(l.toString(), "{}");
        l.put(1L << 40, "x");
        l.put(-1, l);
        same(l.toString(), "{-1=(this Map), 1099511627776=x}");
        final SparseBooleanArray f = new SparseBooleanArray(), g = new SparseBooleanArray(50);
        f.put(1, true);
        g.put(1, true);
        same(f.equals(g) && f.hashCode() == g.hashCode(), true);
        g.put(1, false);
        same(f.equals(g), false);
    }

    // The same random steps with a container and with a list that is kept the simple way. ------------

    private static Object randomKey(Random r) {
        final int n = r.nextInt(40);
        return n == 0 ? null : n < 20 ? (Object) (n - 10) : new Key("k" + n, n % 5);
    }

    private static int hash(Object key) {
        return key == null ? 0 : key.hashCode();
    }

    private static int find(List<Object[]> model, Object key) {
        for (int i = 0; i < model.size(); i++) if (Objects.equals(model.get(i)[0], key)) return i;
        return -1;
    }

    private static void insert(List<Object[]> model, Object key, Object value) {
        int at = 0;
        while (at < model.size() && hash(model.get(at)[0]) <= hash(key)) at++;
        model.add(at, new Object[] {key, value});
    }

    private static void randomMap(int seed) {
        final Random r = new Random(seed);
        final ArrayMap<Object, Object> map = r.nextBoolean() ? new ArrayMap<>() : new ArrayMap<>(r.nextInt(20));
        final List<Object[]> model = new ArrayList<>();
        final int growing = 40 + r.nextInt(50);
        for (int step = 0; step < 400; step++) {
            final Object key = randomKey(r);
            final int at = find(model, key);
            if (r.nextInt(100) < growing) {
                same(map.put(key, step), at < 0 ? null : model.get(at)[1]);
                if (at < 0) insert(model, key, step);
                else model.get(at)[1] = step;
            } else if (r.nextBoolean()) {
                same(map.remove(key), at < 0 ? null : model.remove(at)[1]);
            } else if (!model.isEmpty()) {
                final int index = r.nextInt(model.size());
                same(map.removeAt(index), model.remove(index)[1]);
            }
            same(map.size(), model.size());
            for (int i = 0; i < model.size(); i++) {
                same(map.keyAt(i), model.get(i)[0]);
                same(map.valueAt(i), model.get(i)[1]);
                same(map.indexOfKey(model.get(i)[0]), i);
            }
        }
    }

    private static void randomSet(int seed) {
        final Random r = new Random(seed);
        final ArraySet<Object> set = r.nextBoolean() ? new ArraySet<>() : new ArraySet<>(r.nextInt(20));
        final List<Object[]> model = new ArrayList<>();
        final int growing = 40 + r.nextInt(50);
        for (int step = 0; step < 400; step++) {
            final Object key = randomKey(r);
            final int at = find(model, key);
            if (r.nextInt(100) < growing) {
                same(set.add(key), at < 0);
                if (at < 0) insert(model, key, null);
            } else if (r.nextInt(10) == 0) {
                final int divisor = 2 + r.nextInt(3);
                same(set.removeIf(k -> hash(k) % divisor == 0), model.removeIf(e -> hash(e[0]) % divisor == 0));
            } else {
                same(set.remove(key), at >= 0);
                if (at >= 0) model.remove(at);
            }
            same(set.size(), model.size());
            for (int i = 0; i < model.size(); i++) {
                same(set.valueAt(i), model.get(i)[0]);
                same(set.indexOf(model.get(i)[0]), i);
            }
        }
    }
}
