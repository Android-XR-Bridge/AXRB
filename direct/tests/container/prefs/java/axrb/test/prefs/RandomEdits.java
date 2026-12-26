package axrb.test.prefs;

import android.app.Activity;
import android.content.SharedPreferences;
import java.util.ArrayList;
import java.util.HashMap;
import java.util.LinkedHashSet;
import java.util.List;
import java.util.Map;
import java.util.Random;
import java.util.Set;

/**
 * Random edits of several files by several threads, the same ones for the same
 * seed. What the app reads is checked against a map here; what is in the files
 * at the end, against a run that writes them in apply().
 */
final class RandomEdits {
    private static final int ROUNDS = 8, FILES = 2, PHASES = 4, STEPS = 25;

    /** One thread's share of a file: only it changes these keys. */
    private static final class Share {
        final Map<String, Object> want = new HashMap<>();
    }

    private final Activity activity;
    private final List<Throwable> failed = new ArrayList<>();
    final StringBuilder heard = new StringBuilder();  // main thread

    RandomEdits(Activity activity) {
        this.activity = activity;
    }

    private static void same(Object got, Object want) {
        if (!got.equals(want)) throw new AssertionError("got <" + got + ">, want <" + want + ">");
    }

    void run(long seed) throws Exception {
        final Random random = new Random(seed);
        // Held strongly here: listeners are weak on Android.
        final List<SharedPreferences.OnSharedPreferenceChangeListener> listeners = new ArrayList<>();
        for (int round = 0; round < ROUNDS; round++) {
            final int threads = 1 + random.nextInt(4);
            final SharedPreferences[] files = new SharedPreferences[FILES];
            final Share[][] shares = new Share[threads][FILES];
            for (int f = 0; f < FILES; f++) {
                files[f] = open(round, f);
                for (Share[] own : shares) own[f] = new Share();
            }
            for (int phase = 0; phase < PHASES; phase++) {
                if (threads == 1) {  // else their order is a matter of chance
                    for (int f = 0; f < FILES; f++) {
                        final String name = " " + round + "." + f + ".";
                        listeners.add((from, key) -> heard.append(name).append(key));
                        files[f].registerOnSharedPreferenceChangeListener(listeners.get(listeners.size() - 1));
                    }
                }
                final Thread[] running = new Thread[threads];
                for (int t = 0; t < threads; t++) {
                    final Random own = new Random(random.nextLong());
                    final Share[] share = shares[t];
                    final String prefix = "t" + t + "_";
                    running[t] = new Thread(() -> {
                        try {
                            for (int i = 0; i < STEPS; i++) {
                                final int f = own.nextInt(FILES);
                                edit(own, files[f], share[f].want, prefix, threads == 1);
                            }
                        } catch (Throwable e) {
                            synchronized (failed) {
                                failed.add(e);
                            }
                        }
                    });
                    running[t].start();
                }
                for (Thread t : running) t.join();
                same(failed.toString(), "[]");
                for (int f = 0; f < FILES; f++) {
                    final Map<String, Object> all = new HashMap<>();
                    for (Share[] own : shares) all.putAll(own[f].want);
                    same(files[f].getAll(), all);
                    if (random.nextInt(4) != 0) continue;
                    // Gone, and begun again; what was applied to the old one must not come back.
                    same(activity.deleteSharedPreferences(name(round, f)), true);
                    files[f] = open(round, f);
                    same(files[f].getAll().isEmpty(), true);
                    for (Share[] own : shares) own[f].want.clear();
                }
            }
        }
    }

    private static String name(int round, int file) {
        return "random" + round + "_" + file;
    }

    private SharedPreferences open(int round, int file) {
        return activity.getSharedPreferences(name(round, file), Activity.MODE_PRIVATE);
    }

    private static void edit(Random random, SharedPreferences p, Map<String, Object> want, String prefix, boolean alone) {
        final SharedPreferences.Editor e = p.edit();
        if (alone && random.nextInt(12) == 0) {  // before the rest, wherever it is called
            e.clear();
            want.clear();
        }
        final Map<String, Object> changes = new HashMap<>();
        for (int n = random.nextInt(5); n >= 0; n--) {
            final String key = prefix + random.nextInt(12);
            final Object value;
            switch (random.nextInt(8)) {
                case 0: e.putInt(key, (Integer) (value = random.nextInt())); break;
                case 1: e.putLong(key, (Long) (value = random.nextLong())); break;
                case 2: e.putFloat(key, (Float) (value = random.nextFloat())); break;
                case 3: e.putBoolean(key, (Boolean) (value = random.nextBoolean())); break;
                case 4: {
                    final Set<String> words = new LinkedHashSet<>();
                    for (int i = random.nextInt(4); i > 0; i--) words.add("w<" + random.nextInt(9) + "> & \"q\"");
                    e.putStringSet(key, words);
                    value = words;
                    break;
                }
                case 5: e.remove(key); value = null; break;
                default: {
                    final StringBuilder text = new StringBuilder("\u00e4 <&>\n");
                    for (int i = random.nextInt(200); i > 0; i--) text.append((char) (' ' + random.nextInt(90)));
                    e.putString(key, (String) (value = text.toString()));
                }
            }
            changes.put(key, value);
        }
        if (random.nextInt(5) == 0) same(e.commit(), true);
        else e.apply();
        for (Map.Entry<String, Object> c : changes.entrySet()) {
            if (c.getValue() == null) want.remove(c.getKey());
            else want.put(c.getKey(), c.getValue());
        }
        for (String key : changes.keySet()) same(p.contains(key), want.containsKey(key));
    }
}
