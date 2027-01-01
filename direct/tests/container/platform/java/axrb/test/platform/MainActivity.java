package axrb.test.platform;

import android.app.Activity;
import android.app.ActivityManager;
import android.app.Application;
import android.app.UiModeManager;
import android.content.BroadcastReceiver;
import android.content.ComponentName;
import android.content.ContentValues;
import android.content.Context;
import android.content.Intent;
import android.content.IntentFilter;
import android.content.ServiceConnection;
import android.content.pm.PackageInfo;
import android.content.pm.PackageManager;
import android.content.res.Configuration;
import android.database.Cursor;
import android.database.DatabaseUtils;
import android.database.sqlite.SQLiteConstraintException;
import android.database.sqlite.SQLiteDatabase;
import android.database.sqlite.SQLiteException;
import android.database.sqlite.SQLiteOpenHelper;
import android.database.sqlite.SQLiteQueryBuilder;
import android.database.sqlite.SQLiteStatement;
import android.media.AudioFocusRequest;
import android.media.AudioManager;
import android.media.MediaDrm;
import android.media.UnsupportedSchemeException;
import android.os.Bundle;
import android.os.ConditionVariable;
import android.os.Handler;
import android.os.IBinder;
import android.os.ParcelFileDescriptor;
import android.os.SystemClock;
import android.os.storage.StorageManager;
import android.system.ErrnoException;
import android.system.Os;
import android.system.OsConstants;
import android.system.StructPollfd;
import android.system.StructStat;
import android.text.Html;
import android.text.SpannableStringBuilder;
import android.text.Spanned;
import android.text.TextUtils;
import android.util.AttributeSet;
import android.util.Log;
import android.view.View;
import android.webkit.CookieManager;
import android.webkit.MimeTypeMap;
import android.webkit.URLUtil;
import android.webkit.WebResourceError;
import android.webkit.WebResourceRequest;
import android.webkit.WebView;
import android.webkit.WebViewClient;
import java.io.File;
import java.io.FileDescriptor;
import java.io.FileOutputStream;
import java.io.RandomAccessFile;
import java.io.IOException;
import java.net.InetAddress;
import java.net.InetSocketAddress;
import java.nio.MappedByteBuffer;
import java.nio.channels.FileChannel;
import java.nio.file.Files;
import java.nio.file.StandardOpenOption;
import java.net.ServerSocket;
import java.net.Socket;
import java.util.ArrayList;
import java.util.Arrays;
import java.util.Comparator;
import java.util.EnumMap;
import java.util.List;
import java.util.Map;
import java.util.UUID;
import java.util.concurrent.CountDownLatch;
import java.util.concurrent.TimeUnit;
import java.nio.ByteBuffer;
import java.nio.channels.SelectionKey;
import java.nio.channels.Selector;
import java.nio.channels.ServerSocketChannel;
import java.nio.channels.SocketChannel;
import java.util.concurrent.atomic.AtomicInteger;
import org.json.JSONArray;
import org.json.JSONException;
import org.json.JSONObject;
import org.json.JSONStringer;
import org.json.JSONTokener;

/** The parts of Android's Java API that are more than a call to nowhere. Each area reports "ok" or what went wrong. */
public class MainActivity extends Activity {
    interface Test {
        void run() throws Exception;
    }

    private interface Start {
        Process start() throws java.io.IOException;
    }

    /** Only a Windows host has the programs. */
    private static void prints(String want, Start program) throws java.io.IOException {
        try (java.io.InputStream output = program.start().getInputStream()) {
            same(new String(output.readAllBytes()).trim(), want);
        } catch (java.io.IOException e) {
            if (!e.getMessage().contains("No such file")) throw e;
        }
    }

    static void report(String name, Object value) {
        Log.i("Test", "RESULT " + name + "=" + value);
    }

    private static void test(String name, Test test) {
        try {
            test.run();
            report(name, "ok");
        } catch (Throwable e) {
            final StackTraceElement[] trace = e.getStackTrace();
            String where = "";
            for (StackTraceElement t : trace) {
                if (!t.getClassName().startsWith("axrb.test") || t.getMethodName().equals("same")) continue;
                where = t.getMethodName() + ":" + t.getLineNumber();
                break;
            }
            report(name, e + " at " + where);
            Log.e("Test", name, e);
        }
    }

    static void same(Object got, Object want) {
        if (got == null ? want != null : !got.equals(want)) throw new AssertionError("got <" + got + ">, want <" + want + ">");
    }

    static void fails(Class<? extends Throwable> how, Test test) {
        try {
            test.run();
        } catch (Throwable e) {
            if (!how.isInstance(e)) throw new AssertionError("threw " + e, e);
            return;
        }
        throw new AssertionError("did not throw " + how);
    }

    /** Runs the test on the main thread and passes on what it throws. */
    private void onUi(Test test) throws Exception {
        final java.util.concurrent.FutureTask<Void> task = new java.util.concurrent.FutureTask<>(() -> {
            test.run();
            return null;
        });
        runOnUiThread(task);
        try {
            task.get();
        } catch (java.util.concurrent.ExecutionException e) {
            if (e.getCause() instanceof Error) throw (Error) e.getCause();
            throw (Exception) e.getCause();
        }
    }

    @Override
    public View onCreateView(View parent, String name, Context context, AttributeSet attrs) {
        final View own = LayoutTags.create(parent, name, context, attrs);
        return own != null ? own : super.onCreateView(parent, name, context, attrs);
    }

    @Override
    public void onConfigurationChanged(Configuration changed) {
        super.onConfigurationChanged(changed);
        Languages.sTold.add("activity " + changed.locale);
    }

    private static boolean recreated;
    /** As caches are sized: when the app's first class loads. */
    private static final long MAX_MEMORY = Runtime.getRuntime().maxMemory();

    @Override
    protected void onCreate(Bundle state) {
        super.onCreate(state);
        if (recreated) {
            report("recreated", state != null ? state.getString("kept") : "no state");
            report("retained", getLastNonConfigurationInstance());
            test("recreated_language", () -> Configurations.recreated(this));
            finish();
            return;
        }
        final String programs = System.getenv("AXRB_TEST_PROGRAMS");
        if (programs != null) {
            new Thread(() -> {
                test("programs", () -> DatabasePrograms.run(this, programs));
                report("digest", DatabasePrograms.digest);
                finish();
            }).start();
            return;
        }
        new Thread(() -> {
            test("objects", this::objects);
            test("json", this::json);
            test("sqlite_large", new LargeDatabaseTest(this)::run);
            test("xml_text", () -> XmlText.run(this));
            test("xml_pull", XmlPull::run);
            test("preferences", () -> SmallClasses.preferences(this));
            test("uri_matcher", SmallClasses::uris);
            test("colors", Colors::values);
            test("color_spaces", Colors::spaces);
            test("layout_tags", () -> onUi(() -> LayoutTags.asked(this)));
            test("fragments", () -> Fragments.run(this));
            test("themed_contexts", () -> onUi(() -> Themed.contexts(this)));
            test("intents", () -> Intents.copies(this));
            test("intent_uris", () -> Intents.uris(this));
            test("rects", Rects::values);
            test("date_patterns", () -> Dates.patterns(this));
            test("date_format", () -> Dates.format(this));
            test("date_spans", () -> Dates.spans(this));
            test("file_sizes", () -> Dates.sizes(this));
            test("bundle_streams", BundleStreams::run);
            test("sqlite", this::sqlite);
            test("sqlite_helper", this::helper);
            test("sqlite_threads", this::threads);
            test("sqlite_errors", this::errors);
            final WalTest wal = new WalTest(this);
            test("sqlite_wal", wal::readDuringTransaction);
            test("sqlite_wal_own", wal::own);
            test("sqlite_wal_one_connection", wal::oneConnection);
            test("sqlite_wal_statistics", wal::statistics);
            test("sqlite_wal_schema", wal::schema);
            test("sqlite_wal_cancel", wal::cancel);
            test("sqlite_wal_modes", wal::modes);
            test("sqlite_wal_stress", wal::stress);
            test("sqlite_wal_log", wal::log);
            test("sqlite_wal_failures", wal::failures);
            test("os_files", this::files);
            test("java_files", this::javaFiles);
            test("expansion", this::expansion);
            test("os_renames", () -> Renames.run(this));
            test("atomic_file", () -> Saving.atomicFile(this));
            test("base64_streams", Saving::base64);
            test("path_measure", Measures::run);
            test("path_trim", () -> Trims.run(this));
            test("os_sockets", this::sockets);
            test("file_ways", () -> FileWays.run(this));
            test("text", this::text);
            test("containers", Containers::run);
            test("system_colors", () -> SystemColors.run(this));
            test("locations", Places::run);
            test("util_values", Values::run);
            test("distances", Places::distances);
            test("text_direction", Directions::run);
            test("interface_methods", () -> Answers.run(this));
            test("services", this::services);
            test("messengers", () -> Speaking.run(this));
            test("broadcasts", this::broadcasts);
            test("content_observers", () -> Observers.run(this));
            test("typed_getters", TypedGetters::run);
            test("managers", this::managers);
            test("memory", this::memory);
            test("edit_keys", () -> EditKeys.run(this));
            test("parcel_values", () -> ParcelValues.run(this));
            test("configurations", Configurations::values);
            test("user_languages", () -> Configurations.user(this));
            test("language_choice", () -> Configurations.texts(this));
            test("locale_lists", Configurations::locales);
            test("configuration_update", () -> Configurations.update(this));
            test("configuration_contexts", () -> Configurations.contexts(this));
            test("configuration_threads", () -> Configurations.contextThreads(this));
            test("configuration_lists", () -> Configurations.contextLists(this));
            test("native_configuration", () -> NativeConfiguration.run(this));
            test("app_languages", () -> Languages.choose(this));
            test("process_name", this::processName);
            test("package", this::packages);
            test("package_flags", () -> PackageFlags.getters(this));
            test("path", Outlines::run);
            test("path_op", Unions::run);
            test("region", Regions::run);
            test("provider_client", () -> Providers.run(this));
            test("path_interpolator", () -> Easings.run(this));
            test("path_animation", () -> PathAnimations.run(this));
            test("package_getters", () -> Packages.run(this));
            test("manifest_properties", () -> Properties.read(this));
            test("intents_in_xml", () -> Links.run(this));
            test("keyframes", () -> Keyframes.run(this));
            test("xml_animators", () -> XmlAnimators.run(this));
            test("animator_starts", () -> AnimatorStarts.run(this));
            test("state_animators", () -> StateAnimators.run(this));
            test("hidden_setters", HiddenSetters::run);
            test("moving_vectors", () -> MovingVectors.run(this));
            test("disk_space", () -> DiskSpace.run(this));
            test("web", this::web);
            test("bundles", () -> Bundles.run(this));
            test("plugin", this::plugin);
            test("scrollers", () -> Scrolls.run(this));
            test("velocities", Velocities::run);
            test("edge_effect", () -> Edges.run(this));
            test("public_members", PublicMembers::run);
            test("progress_bars", () -> ProgressBars.run(this));
            test("many_threads", this::manyThreads);
            test("large_method", this::largeMethod);
            test("motion_history", MotionHistory::run);
            recreated = true;
            runOnUiThread(() -> {
                Configurations.setHebrew(this);
                recreate();
            });
        }).start();
    }

    /** More threads at a time in native code than can run (the test sets AXRB_DIRECT_THREAD_LIMIT): an error to catch. */
    private void manyThreads() throws Exception {
        final int count = 90;
        final int uid = Os.getuid();
        final AtomicInteger worked = new AtomicInteger(), refused = new AtomicInteger();
        final CountDownLatch called = new CountDownLatch(count), done = new CountDownLatch(1);
        for (int i = 0; i < count; i++) {
            new Thread(() -> {
                try {
                    if (Os.getuid() == uid) worked.incrementAndGet();
                } catch (OutOfMemoryError e) {
                    if (e.getMessage().startsWith("pthread_create")) refused.incrementAndGet();
                }
                called.countDown();
                try {
                    done.await();
                } catch (InterruptedException e) {
                }
            }).start();
        }
        final boolean all = called.await(30, TimeUnit.SECONDS);
        done.countDown();
        same(all, true);
        same(worked.get() + refused.get(), count);
        same(worked.get() > 0 && refused.get() > 0, true);
    }

    @Override
    protected void onSaveInstanceState(Bundle state) {
        super.onSaveInstanceState(state);
        state.putString("kept", "yes");
    }

    @Override
    public Object onRetainNonConfigurationInstance() {
        return "object";
    }

    // ------------------------------------------------------------------------------

    /** Changes each expansion file in the way it is named after (test_container.py: the originals must not change). */
    private void expansion() throws Exception {
        final File[] files = getObbDir().listFiles();
        final byte[] text = "app".getBytes();
        for (File file : files != null ? files : new File[0]) {
            switch (file.getName()) {
                case "open": {
                    final FileDescriptor fd = Os.open(file.getPath(), OsConstants.O_RDWR, 0);
                    Os.pwrite(fd, text, 0, text.length, 100);
                    Os.close(fd);
                    break;
                }
                case "truncate": {
                    final FileDescriptor fd = Os.open(file.getPath(), OsConstants.O_WRONLY | OsConstants.O_TRUNC, 0);
                    Os.close(fd);
                    break;
                }
                case "append":
                    try (FileOutputStream out = new FileOutputStream(file, true)) { out.write(text); }
                    break;
                case "map":
                    try (RandomAccessFile f = new RandomAccessFile(file, "rw")) {
                        final MappedByteBuffer map = f.getChannel().map(FileChannel.MapMode.READ_WRITE, 0, 4096);
                        map.put(text);
                        map.force();
                    }
                    break;
                case "descriptor":
                    try (ParcelFileDescriptor fd = ParcelFileDescriptor.open(file, ParcelFileDescriptor.MODE_READ_WRITE);
                            FileOutputStream out = new FileOutputStream(fd.getFileDescriptor())) {
                        out.write(text);
                    }
                    break;
                case "nio":
                    Files.write(file.toPath(), text, StandardOpenOption.APPEND);
                    break;
                case "database":
                    try (SQLiteDatabase db = SQLiteDatabase.openDatabase(file.getPath(), null, SQLiteDatabase.OPEN_READWRITE)) {
                        db.execSQL("INSERT INTO t VALUES (2)");
                    }
                    break;
                case "time": same(file.setLastModified(1000000000000L), true); break;
                case "readonly": same(file.setReadOnly(), true); break;
                case "rename": same(file.renameTo(new File(getFilesDir(), "renamed")), true); break;
                case "delete": same(file.delete(), true); break;
                default: throw new IllegalStateException(file.getName());
            }
        }
    }
    private enum Size { SMALL, LARGE }

    private static class Words extends ArrayList<String> {}

    /** The constructors of these only call the superclass's, and R8 removes some of them. */
    private void objects() {
        final List<String> words = new Words();
        words.addAll(Arrays.asList("b", "a"));
        words.sort(new Comparator<String>() {
            @Override
            public int compare(String a, String b) {
                return a.compareTo(b);
            }
        });
        same(words.toString() + words.getClass().getSuperclass().getName(), "[a, b]java.util.ArrayList");
        final Map<Size, String> sizes = new EnumMap<>(Size.class);
        for (Size size : Size.values()) sizes.computeIfAbsent(size, s -> s.name() + s.ordinal());
        same(sizes.toString(), "{SMALL=SMALL0, LARGE=LARGE1}");
    }

    private void json() throws Exception {
        final JSONObject o = new JSONObject("{\"a\":1,\"b\":[true,null,2.5,\"x\\u0041\\n\"],\"c\":{\"d\":\"1234567890123\"},\"e\":'single'}");
        same(o.getInt("a"), 1);
        same(o.getJSONArray("b").getString(3), "xA\n");
        same(o.getJSONArray("b").isNull(1), true);
        same(o.getJSONArray("b").getDouble(2), 2.5);
        same(o.getJSONObject("c").getLong("d"), 1234567890123L);
        same(o.optString("none", "other"), "other");
        same(o.optInt("e", 7), 7);
        same(o.has("e") && !o.has("f"), true);
        fails(JSONException.class, () -> o.getInt("none"));
        fails(JSONException.class, () -> new JSONObject("{\"a\":"));
        fails(JSONException.class, () -> new JSONArray("{}"));
        fails(JSONException.class, () -> o.put("nan", Double.NaN));
        final JSONObject out = new JSONObject().put("s", "a\"/\\\u0001").put("n", 3.0).put("l", 5L).put("z", JSONObject.NULL).put("gone", null);
        same(out.toString(), "{\"s\":\"a\\\"\\/\\\\\\u0001\",\"n\":3,\"l\":5,\"z\":null}");
        same(new JSONObject(out.toString()).getString("s"), "a\"/\\\u0001");
        same(new JSONArray(Arrays.asList(1, "b")).toString(), "[1,\"b\"]");
        same(new JSONObject().put("a", new JSONArray().put(1)).toString(2), "{\n  \"a\": [\n    1\n  ]\n}");
        same(new JSONStringer().object().key("k").array().value(1).value("v").endArray().endObject().toString(), "{\"k\":[1,\"v\"]}");
        same(new JSONTokener("0x10 ").nextValue(), 16);
        same(new JSONObject().accumulate("m", 1).accumulate("m", 2).toString(), "{\"m\":[1,2]}");
    }

    private void sqlite() throws Exception {
        deleteDatabase("own.db");
        final SQLiteDatabase db = openOrCreateDatabase("own.db", 0, null);
        same(db.getPath(), getDatabasePath("own.db").getPath());
        db.execSQL("CREATE TABLE t (_id INTEGER PRIMARY KEY AUTOINCREMENT, name TEXT UNIQUE, score REAL, data BLOB)");
        final ContentValues v = new ContentValues();
        v.put("name", "Ünï 😀");
        v.put("score", 1.5);
        v.put("data", new byte[] {1, 0, 2});
        same(db.insert("t", null, v), 1L);
        same(db.insert("t", null, v), -1L);  // not unique
        same(db.insertWithOnConflict("t", null, v, SQLiteDatabase.CONFLICT_IGNORE), -1L);
        same(db.replace("t", null, v) > 1, true);
        db.execSQL("INSERT INTO t (name, score) VALUES (?, ?)", new Object[] {"b", 3});
        try (Cursor c = db.query("t", null, "name <> ?", new String[] {"b"}, null, null, "_id")) {
            same(c.getCount(), 1);
            same(Arrays.toString(c.getColumnNames()), "[_id, name, score, data]");
            same(c.isBeforeFirst() && c.moveToFirst() && c.isLast(), true);
            same(c.getString(c.getColumnIndexOrThrow("name")), "Ünï 😀");
            same(c.getDouble(2), 1.5);
            same(c.getString(2), "1.5");
            same(Arrays.toString(c.getBlob(3)), "[1, 0, 2]");
            same(c.getType(3), Cursor.FIELD_TYPE_BLOB);
            same(c.moveToNext(), false);
            fails(RuntimeException.class, () -> c.getInt(0));
        }
        db.beginTransaction();
        try {
            final SQLiteStatement insert = db.compileStatement("INSERT INTO t (name, score) VALUES (?, ?)");
            for (int i = 0; i < 2000; i++) {
                insert.bindString(1, "n" + i);
                insert.bindLong(2, i);
                same(insert.executeInsert() > 0, true);
            }
            insert.close();
            db.setTransactionSuccessful();
        } finally {
            db.endTransaction();
        }
        same(DatabaseUtils.queryNumEntries(db, "t"), 2002L);
        // Rolled back, by a nested one that was not successful.
        db.beginTransaction();
        db.delete("t", null, null);
        db.beginTransaction();
        db.endTransaction();
        db.setTransactionSuccessful();
        db.endTransaction();
        same(DatabaseUtils.longForQuery(db, "SELECT count(*) FROM t WHERE score >= ?", new String[] {"1990"}), 10L);  // The column makes it a number.
        same(DatabaseUtils.longForQuery(db, "SELECT count(*) FROM t WHERE score >= CAST(? AS REAL)", new String[] {"1990"}), 10L);
        v.clear();
        v.put("score", 0);
        same(db.update("t", v, "name LIKE ?", new String[] {"n199_"}), 10);
        same(db.delete("t", "score = 0", null), 11);
        same(DatabaseUtils.stringForQuery(db, "SELECT group_concat(name, '+') FROM (SELECT name FROM t WHERE name IN ('b', 'n5') ORDER BY name COLLATE LOCALIZED DESC)", null), "n5+b");
        final SQLiteQueryBuilder q = new SQLiteQueryBuilder();
        q.setTables("t");
        q.appendWhere("score > 1");
        same(q.buildQuery(new String[] {"name"}, "score < 4", null, null, "name", "2"), "SELECT name FROM t WHERE (score > 1) AND (score < 4) ORDER BY name LIMIT 2");
        // Another file, by its Android path.
        db.execSQL("ATTACH DATABASE '" + getDatabasePath("second.db").getPath() + "' AS second");
        db.execSQL("CREATE TABLE IF NOT EXISTS second.s (x)");
        same(getDatabasePath("second.db").isFile(), true);
        same(db.isDatabaseIntegrityOk(), true);
        same(db.enableWriteAheadLogging() && db.isWriteAheadLoggingEnabled(), true);
        db.close();
        same(db.isOpen(), false);
        fails(IllegalStateException.class, () -> db.rawQuery("SELECT 1", null).getCount());
        same(Arrays.asList(databaseList()).containsAll(Arrays.asList("own.db", "second.db")), true);
        same(deleteDatabase("own.db") && !getDatabasePath("own.db").exists(), true);
        try (SQLiteDatabase memory = SQLiteDatabase.create(null)) {
            same(DatabaseUtils.stringForQuery(memory, "SELECT sqlite_version()", null).startsWith("3."), true);
        }
    }

    private static final class Helper extends SQLiteOpenHelper {
        final StringBuilder calls = new StringBuilder();

        Helper(Context context, int version) {
            super(context, "helper.db", null, version);
        }

        @Override
        public void onCreate(SQLiteDatabase db) {
            calls.append("create ");
            db.execSQL("CREATE TABLE h (x)");
            db.execSQL("INSERT INTO h VALUES (42)");
        }

        @Override
        public void onUpgrade(SQLiteDatabase db, int from, int to) {
            calls.append(from).append('>').append(to).append(' ');
            db.execSQL("ALTER TABLE h ADD COLUMN y DEFAULT 'new'");
        }

        @Override
        public void onOpen(SQLiteDatabase db) {
            calls.append("open");
        }
    }

    private void helper() throws Exception {
        deleteDatabase("helper.db");
        final Helper one = new Helper(this, 1);
        same(DatabaseUtils.longForQuery(one.getWritableDatabase(), "SELECT x FROM h", null), 42L);
        same(one.getReadableDatabase() == one.getWritableDatabase(), true);
        same(one.calls.toString(), "create open");
        one.close();
        final Helper two = new Helper(this, 3);
        same(DatabaseUtils.stringForQuery(two.getReadableDatabase(), "SELECT y FROM h", null), "new");
        same(two.calls.toString(), "1>3 open");
        two.close();
        fails(SQLiteException.class, () -> new Helper(this, 2).getWritableDatabase());
        // A file that is no database is replaced.
        try (FileOutputStream out = new FileOutputStream(getDatabasePath("helper.db"))) {
            out.write("this is no database, but it is long enough to be looked at by the library".getBytes());
        }
        final Helper three = new Helper(this, 1);
        same(DatabaseUtils.longForQuery(three.getWritableDatabase(), "SELECT x FROM h", null), 42L);
        three.close();
    }

    /** A transaction keeps other threads out. */
    private void threads() throws Exception {
        final SQLiteDatabase db = SQLiteDatabase.create(null);
        db.execSQL("CREATE TABLE n (x)");
        db.execSQL("INSERT INTO n VALUES (0)");
        final Thread[] all = new Thread[4];
        for (int t = 0; t < all.length; t++) {
            all[t] = new Thread(() -> {
                for (int i = 0; i < 100; i++) {
                    db.beginTransaction();
                    try {
                        final long x = DatabaseUtils.longForQuery(db, "SELECT x FROM n", null);
                        db.execSQL("UPDATE n SET x = " + (x + 1));
                        db.setTransactionSuccessful();
                    } finally {
                        db.endTransaction();
                    }
                }
            });
            all[t].start();
        }
        for (Thread t : all) t.join();
        same(DatabaseUtils.longForQuery(db, "SELECT x FROM n", null), 400L);
        db.close();
    }

    private void errors() throws Exception {
        final SQLiteDatabase db = SQLiteDatabase.create(null);
        db.execSQL("CREATE TABLE u (x NOT NULL)");
        fails(SQLiteConstraintException.class, () -> db.execSQL("INSERT INTO u VALUES (NULL)"));
        try {
            db.rawQuery("SELECT missing FROM u", null);
            throw new AssertionError("compiled");
        } catch (SQLiteException e) {
            same(e.getMessage(), "no such column: missing, while compiling: SELECT missing FROM u (code 1)");
        }
        fails(IllegalArgumentException.class, () -> db.rawQuery("SELECT * FROM u", new String[] {"too many"}));
        fails(IllegalStateException.class, db::endTransaction);
        fails(SQLiteException.class, () -> SQLiteDatabase.openDatabase("/data/none/x.db", null, SQLiteDatabase.OPEN_READONLY));
        db.close();
    }

    // ------------------------------------------------------------------------------

    private void files() throws Exception {
        final String path = getFilesDir() + "/os.txt";
        final FileDescriptor fd = Os.open(path, OsConstants.O_RDWR | OsConstants.O_CREAT | OsConstants.O_TRUNC, 0600);
        same(Os.write(fd, "hello world".getBytes(), 0, 11), 11);
        same(Os.lseek(fd, 6, OsConstants.SEEK_SET), 6L);
        final byte[] word = new byte[8];
        same(Os.read(fd, word, 1, 7), 5);
        same(new String(word, 1, 5), "world");
        Os.ftruncate(fd, 5);
        same(Os.fstat(fd).st_size, 5L);
        Os.close(fd);
        final StructStat stat = Os.stat(path);
        same(OsConstants.S_ISREG(stat.st_mode) && !OsConstants.S_ISDIR(stat.st_mode), true);
        same(Math.abs(stat.st_mtime - System.currentTimeMillis() / 1000) < 60, true);
        Os.rename(path, path + "2");
        try {
            Os.stat(path);
            throw new AssertionError("still there");
        } catch (ErrnoException e) {
            same(e.errno, OsConstants.ENOENT);
            same(e.getMessage(), "stat failed: ENOENT (No such file or directory)");
        }
        Os.remove(path + "2");
        Appending.check(getFilesDir());
        Os.setenv("AXRB_JAVA", "wörd", true);
        same(Os.getenv("AXRB_JAVA"), "wörd");
        Os.setenv("AXRB_JAVA", "no", false);
        same(Os.getenv("AXRB_JAVA"), "wörd");
        same(Arrays.asList(Os.environ()).contains("AXRB_JAVA=wörd"), true);
        same(System.getenv("AXRB_JAVA"), "wörd");
        final java.util.Map<String, String> environment = System.getenv();
        for (final String entry : Os.environ()) same(entry, entry.split("=")[0] + "=" + environment.get(entry.split("=")[0]));
        same(environment.size(), Os.environ().length);  // None of the PC's.
        same(environment.get("ANDROID_ROOT") + " " + System.getenv("ANDROID_DATA") + " " + System.getenv("AXRB_NONE"), "/system /data null");
        fails(UnsupportedOperationException.class, () -> environment.put("AXRB_JAVA", ""));
        fails(NullPointerException.class, () -> System.getenv(null));
        final ProcessBuilder program = new ProcessBuilder("cmd.exe", "/c", "echo %ANDROID_ROOT% %AXRB_PROGRAM% %ANDROID_DATA%");
        same(program.environment(), environment);
        program.environment().put("AXRB_PROGRAM", "yes");
        program.environment().remove("ANDROID_DATA");
        same(program.environment().size(), environment.size());  // It stays as the app left it.
        same(new ProcessBuilder().environment(), environment);
        prints("/system yes %ANDROID_DATA%", program::start);
        // Without a question for the environment: every way to start a program.
        final String line = "cmd.exe /c echo %ANDROID_ROOT% %AXRB_PROGRAM% %USERPROFILE%";
        final String[] words = line.split(" "), none = null, own = {"AXRB_PROGRAM=own"};
        final Runtime runtime = Runtime.getRuntime();
        prints("/system %AXRB_PROGRAM% %USERPROFILE%", () -> new ProcessBuilder(words).start());
        prints("/system %AXRB_PROGRAM% %USERPROFILE%", () -> runtime.exec(line));
        prints("/system %AXRB_PROGRAM% %USERPROFILE%", () -> runtime.exec(words));
        prints("/system %AXRB_PROGRAM% %USERPROFILE%", () -> runtime.exec(line, none));
        prints("/system %AXRB_PROGRAM% %USERPROFILE%", () -> runtime.exec(words, none));
        prints("/system %AXRB_PROGRAM% %USERPROFILE%", () -> runtime.exec(line, none, null));
        prints("/system %AXRB_PROGRAM% %USERPROFILE%", () -> runtime.exec(words, none, null));
        prints("%ANDROID_ROOT% own %USERPROFILE%", () -> runtime.exec(line, own));
        prints("%ANDROID_ROOT% own %USERPROFILE%", () -> runtime.exec(words, own, null));
        Os.unsetenv("AXRB_JAVA");
        same(Os.getenv("AXRB_JAVA"), null);
        same(System.getenv("AXRB_JAVA") + " " + System.getenv().get("AXRB_JAVA"), "null null");
        same(Os.getpid(), android.os.Process.myPid());
        same(Os.sysconf(OsConstants._SC_PAGESIZE) >= 4096, true);
        same(Os.statvfs("/vendor").f_blocks > 0, true);  // on every device, not here
        for (final String missing : new String[] {"/none", "/data/none", "none", ""}) {
            try {
                Os.statvfs(missing);
                same(missing, "an error");
            } catch (ErrnoException e) {
                same(e.errno, OsConstants.ENOENT);
            }
        }
        final FileDescriptor folder = Os.open("/data", OsConstants.O_RDONLY, 0);
        same(Os.fstatvfs(folder).f_blocks > 0, true);
        Os.close(folder);
        try {
            Os.fstatvfs(folder);
            same("closed descriptor", "an error");
        } catch (ErrnoException e) {
            same(e.errno, OsConstants.EBADF);
        }
        same(Os.uname().machine, "aarch64");
        same(Os.statvfs("/data").f_blocks > 0, true);
        same(android.os.Environment.getDownloadCacheDirectory().isDirectory(), true);
        // A pipe between Java's streams.
        final ParcelFileDescriptor[] pipe = ParcelFileDescriptor.createPipe();
        final StructPollfd poll = new StructPollfd();
        poll.fd = pipe[0].getFileDescriptor();
        poll.events = (short) OsConstants.POLLIN;
        same(Os.poll(new StructPollfd[] {poll}, 0), 0);
        final byte[] big = new byte[200000];
        for (int i = 0; i < big.length; i++) big[i] = (byte) (i * 7);
        new Thread(() -> {
            try (FileOutputStream out = new ParcelFileDescriptor.AutoCloseOutputStream(pipe[1])) {
                out.write(big);
            } catch (Exception e) {
                Log.e("Test", "pipe", e);
            }
        }).start();
        try (ParcelFileDescriptor.AutoCloseInputStream in = new ParcelFileDescriptor.AutoCloseInputStream(pipe[0])) {
            same(Arrays.equals(in.readAllBytes(), big), true);
        }
    }

    /** java.io.File's attributes, which one native call answers or, for the odd ones, the JDK by the host path. */
    private void javaFiles() throws Exception {
        final File dir = new File(getFilesDir(), "queries");
        same(dir.exists() || dir.isDirectory() || dir.isFile() || dir.length() != 0 || dir.lastModified() != 0, false);
        same(dir.mkdir(), true);
        same(dir.exists() && dir.isDirectory() && !dir.isFile() && dir.lastModified() > 0, true);
        // Names Windows does not have, and one of its devices.
        for (String name : new String[] {"plain.txt", ".hidden", "a:b?", "dot.", "w\u00f6rd \u4e2d", "aux"}) {
            final File file = new File(dir, name);
            same(file.exists() || file.length() != 0 || file.lastModified() != 0, false);
            same(file.isHidden(), name.startsWith("."));
            try (FileOutputStream out = new FileOutputStream(file)) {
                for (int size = 1; size <= 3; size++) {
                    out.write(size);  // seen while it is open, as on Android
                    same(file.length(), (long) size);
                }
            }
            same(file.isFile() && !file.isDirectory() && file.canRead() && file.canWrite(), true);
            same(Os.stat(file.getPath()).st_size, 3L);
            for (long time : new long[] {1234567890123L, 0}) {
                same(file.setLastModified(time), true);
                same(file.lastModified(), time);
            }
            same(file.delete(), true);
            same(file.exists() || file.length() != 0 || file.lastModified() != 0, false);
        }
        // Longer than Windows' 260 characters.
        File deep = dir;
        while (deep.getPath().length() < 400) deep = new File(deep, "a directory with a long name, one of several");
        same(deep.mkdirs() && deep.isDirectory() && deep.lastModified() > 0, true);
        final File below = new File(deep, "file");
        try (FileOutputStream out = new FileOutputStream(below)) {
            out.write(new byte[7]);
        }
        same(below.isFile() && below.length() == 7 && below.lastModified() > 0, true);
        for (File f = below; !f.equals(getFilesDir()); f = f.getParentFile()) same(f.delete(), true);
        // No file of the host behind these, and a link before one.
        same(new File("/proc/self/status").isFile(), true);
        same(new File("/data").isDirectory(), true);
        final File shared = new File("/sdcard/queries.txt");
        try (FileOutputStream out = new FileOutputStream(shared)) {
            out.write(1);
        }
        same(new File("/storage/emulated/0/queries.txt").length(), 1L);
        same(shared.delete() && !new File("/storage/emulated/0/queries.txt").exists(), true);
    }

    static {
        System.loadLibrary("platformtest");
    }

    private static native int writeToNobody();

    private void sockets() throws Exception {
        selector();
        final InetAddress local = InetAddress.getByName("127.0.0.1");
        final FileDescriptor server = Os.socket(OsConstants.AF_INET, OsConstants.SOCK_STREAM, 0);
        Os.bind(server, local, 0);
        Os.listen(server, 1);
        final int port = ((InetSocketAddress) Os.getsockname(server)).getPort();
        final FileDescriptor client = Os.socket(OsConstants.AF_INET, OsConstants.SOCK_STREAM, 0);
        Os.connect(client, local, port);
        final InetSocketAddress peer = new InetSocketAddress(0);
        final FileDescriptor accepted = Os.accept(server, peer);
        same(peer.getAddress(), local);
        Os.write(client, new byte[] {1, 2, 3}, 0, 3);
        final byte[] got = new byte[3];
        same(Os.read(accepted, got, 0, 3), 3);
        same(got[2], (byte) 3);
        for (FileDescriptor fd : new FileDescriptor[] {client, accepted, server}) Os.close(fd);
        same(writeToNobody(), OsConstants.EPIPE);
        same(Os.inet_pton(OsConstants.AF_INET, "example.com"), null);
        // A shutdown wakes who reads.
        try (ServerSocket listener = new ServerSocket(0, 1, local); Socket reader = new Socket(local, listener.getLocalPort())) {
            reader.setSoTimeout(5000);
            final Thread other = new Thread(() -> {
                SystemClock.sleep(100);
                try {
                    reader.shutdownInput();
                } catch (IOException e) {
                    Log.e("Test", "shutdownInput", e);
                }
            });
            other.start();
            same(reader.getInputStream().read(), -1);
            other.join();
        }
    }

    // One thread for several connections, as network libraries do it.
    private void selector() throws Exception {
        final InetAddress local = InetAddress.getByName("127.0.0.1");
        try (Selector selector = Selector.open(); ServerSocketChannel server = ServerSocketChannel.open()) {
            server.bind(new InetSocketAddress(local, 0));
            server.configureBlocking(false);
            server.register(selector, SelectionKey.OP_ACCEPT);
            same(selector.selectNow(), 0);
            try (SocketChannel client = SocketChannel.open(server.getLocalAddress())) {
                same(selector.select(5000), 1);
                selector.selectedKeys().clear();
                try (SocketChannel accepted = server.accept()) {
                    accepted.configureBlocking(false);
                    final SelectionKey key = accepted.register(selector, SelectionKey.OP_READ);
                    client.write(ByteBuffer.wrap(new byte[] {1, 2, 3}));
                    same(selector.select(5000), 1);
                    same(key.isReadable(), true);
                    same(accepted.read(ByteBuffer.allocate(9)), 3);
                    selector.selectedKeys().clear();
                    final Thread other = new Thread(() -> {
                        SystemClock.sleep(100);
                        selector.wakeup();
                    });
                    other.start();
                    same(selector.select(), 0);
                    other.join();
                }
            }
        }
    }

    private void text() throws Exception {
        final Object mark = new Object();
        final SpannableStringBuilder b = new SpannableStringBuilder("one two");
        b.setSpan(mark, 4, 7, Spanned.SPAN_EXCLUSIVE_EXCLUSIVE);
        b.insert(0, "zero ");
        same(b.getSpanStart(mark) + "-" + b.getSpanEnd(mark), "9-12");
        b.append("!");
        same(b.getSpanEnd(mark), 12);
        same(((Spanned) b.subSequence(9, 13)).getSpans(0, 1, Object.class).length, 1);
        b.delete(5, 12);
        same(b.getSpanStart(mark), -1);
        same(b.toString(), "zero !");
        same(Html.fromHtml("<b>Hi</b> &amp; <i>you</i><br>x &#65;&#x42;  <p>end</p>", 0).toString(), "Hi & you\nx AB \n\nend\n\n");
        same(Html.escapeHtml("<a & \u00fc>"), "&lt;a &amp; &#252;&gt;");
        same(TextUtils.expandTemplate("^2 and ^1", "a", "b").toString(), "b and a");
        same(TextUtils.indexOf("abcabc", 'c', 3), 5);
    }

    // ------------------------------------------------------------------------------

    private void services() throws Exception {
        final CountDownLatch connected = new CountDownLatch(1);
        final IBinder[] binder = new IBinder[1];
        final ServiceConnection connection = new ServiceConnection() {
            @Override
            public void onServiceConnected(ComponentName name, IBinder service) {
                binder[0] = service;
                connected.countDown();
            }

            @Override
            public void onServiceDisconnected(ComponentName name) {}
        };
        final Intent count = new Intent("axrb.test.COUNT").setPackage(getPackageName());
        same(startService(new Intent(count).putExtra("word", "a")).getClassName(), Counter.class.getName());
        same(bindService(new Intent(this, Counter.class), connection, BIND_AUTO_CREATE), true);
        same(connected.await(5, TimeUnit.SECONDS), true);
        startService(new Intent(count).putExtra("word", "b"));
        same(((Counter.Local) binder[0]).service().getPackageName(), getPackageName());
        same(stopService(count), true);  // but it is still bound
        settle();
        same(Counter.events.toString(), "create start1:a bind start2:b ");
        unbindService(connection);
        settle();
        same(Counter.events.toString(), "create start1:a bind start2:b unbind destroy");
        fails(IllegalArgumentException.class, () -> unbindService(connection));
        same(bindService(new Intent("other.app.SERVICE").setPackage("other.app"), connection, BIND_AUTO_CREATE), false);
        same(startService(new Intent("other.app.SERVICE").setPackage("other.app")), null);
        for (int i = 1; i <= 3; i++) startForegroundService(new Intent(this, Worker.class).putExtra("n", i));
        for (int i = 0; i < 100 && !Worker.events.toString().endsWith("destroy"); i++) Thread.sleep(20);
        final String thread = "IntentService[worker] ";
        same(Worker.events.toString(), thread + "1 " + thread + "2 " + thread + "3 destroy");
    }

    /** Waits for what is in the main thread's queue. */
    private void settle() throws Exception {
        for (int i = 0; i < 3; i++) {
            final ConditionVariable done = new ConditionVariable();
            new Handler(getMainLooper()).post(done::open);
            same(done.block(5000), true);
        }
    }

    private void broadcasts() throws Exception {
        final StringBuffer seen = new StringBuffer();
        final BroadcastReceiver receiver = new BroadcastReceiver() {
            @Override
            public void onReceive(Context context, Intent intent) {
                seen.append(context == MainActivity.this ? "" : "?").append(intent.getIntExtra("n", 0)).append(isOrderedBroadcast() ? "o " : " ");
                if (isOrderedBroadcast()) setResultData(getResultData() + " registered");
            }
        };
        final IntentFilter filter = new IntentFilter("axrb.test.PLAIN");
        filter.addAction("axrb.test.ORDERED");
        registerReceiver(receiver, filter);
        sendBroadcast(new Intent("axrb.test.PLAIN").putExtra("n", 1));
        sendBroadcast(new Intent("axrb.test.OTHER").putExtra("n", 2));
        settle();
        same(seen.toString(), "1 ");
        final CountDownLatch last = new CountDownLatch(1);
        final String[] data = new String[1];
        sendOrderedBroadcast(new Intent("axrb.test.ORDERED").setPackage(getPackageName()).putExtra("n", 3), null, new BroadcastReceiver() {
            @Override
            public void onReceive(Context context, Intent intent) {
                data[0] = getResultData();
                last.countDown();
            }
        }, null, RESULT_OK, "start", null);
        same(last.await(5, TimeUnit.SECONDS), true);
        same(data[0], "start declared registered");
        unregisterReceiver(receiver);
        fails(IllegalArgumentException.class, () -> unregisterReceiver(receiver));
        sendBroadcast(new Intent("axrb.test.PLAIN").putExtra("n", 4));
        settle();
        same(seen.toString(), "1 3o ");
    }

    /** Apps ask for it as early as this. */
    private static final String PROCESS = Application.getProcessName();

    private void processName() {
        same(PROCESS, getPackageName());
        same(Application.getProcessName(), getPackageName());
        same(android.os.Process.myProcessName(), getPackageName());
        same(getApplicationInfo().processName, getPackageName());
        same(((ActivityManager) getSystemService(ACTIVITY_SERVICE)).getRunningAppProcesses().get(0).processName, getPackageName());
    }

    private void managers() throws Exception {
        final AudioManager audio = getSystemService(AudioManager.class);
        final AudioFocusRequest request = new AudioFocusRequest.Builder(AudioManager.AUDIOFOCUS_GAIN).build();
        same(audio.requestAudioFocus(request), AudioManager.AUDIOFOCUS_REQUEST_GRANTED);
        same(audio.abandonAudioFocusRequest(request), AudioManager.AUDIOFOCUS_REQUEST_GRANTED);
        same(getSystemService(UiModeManager.class).getCurrentModeType(), Configuration.UI_MODE_TYPE_NORMAL);
        final StorageManager storage = getSystemService(StorageManager.class);
        same(storage.getAllocatableBytes(storage.getUuidForPath(getFilesDir())) > 1 << 20, true);
        for (String name : new String[] {KEYGUARD_SERVICE, MEDIA_SESSION_SERVICE, DOWNLOAD_SERVICE, USB_SERVICE}) same(getSystemService(name) != null, true);
        same(getSystemService("no such service"), null);
        final UUID widevine = new UUID(0xEDEF8BA979D64ACEL, 0xA3C827DCD51D21EDL);
        same(MediaDrm.isCryptoSchemeSupported(widevine), false);
        fails(UnsupportedSchemeException.class, () -> new MediaDrm(widevine));
        same(createDeviceProtectedStorageContext() != null && getApplicationContext().getMainExecutor() != null, true);
    }

    private void memory() throws Exception {
        final ActivityManager manager = getSystemService(ActivityManager.class);
        same(manager.getMemoryClass() + " " + manager.getLargeMemoryClass(), "512 1024");
        final Runtime runtime = Runtime.getRuntime();
        same(MAX_MEMORY, 512L << 20);
        // An app that needs more than its memory class still gets it, and never sees less than nothing free.
        final byte[][] held = new byte[700][];
        for (int i = 0; i < held.length; i++) {
            held[i] = new byte[1 << 20];
            if (i % 50 != 0) continue;
            final long total = runtime.totalMemory(), free = runtime.freeMemory(), max = runtime.maxMemory();
            same(max >= total && max - total + free >= 0, true);
        }
        same(runtime.maxMemory() >= 700L << 20, true);
        same(held[699].length, 1 << 20);
    }

    private void packages() throws Exception {
        final PackageManager pm = getPackageManager();
        final PackageInfo info = pm.getPackageInfo(getPackageName(),
                PackageManager.GET_SERVICES | PackageManager.GET_RECEIVERS | PackageManager.GET_SIGNING_CERTIFICATES);
        same(info.services.length + " " + info.receivers.length, "3 1");
        same(info.signingInfo.getApkContentsSigners().length, 1);
        same(pm.getServiceInfo(new ComponentName(this, Counter.class), 0).name, Counter.class.getName());
        fails(PackageManager.NameNotFoundException.class, () -> pm.getServiceInfo(new ComponentName(this, "No"), 0));
        fails(PackageManager.NameNotFoundException.class, () -> pm.getPackageInfo("com.oculus.nothing", 0));
        same(pm.queryIntentServices(new Intent("axrb.test.COUNT"), 0).size(), 1);
    }

    /** Large.run() (build_apps.py) must do what these few lines do. */
    private void largeMethod() {
        final int rounds = 400000;
        int a = 1, b = 2, c = 3;
        final int[] m = new int[256];
        for (int i = 0; i < rounds; ++i) {
            final int step = (a >>> 5 ^ i) % 300;
            a = b * (2 * step + 3) + c;
            b ^= m[a >>> 3 & 255];
            m[b + step & 255] = a;
            c += a;
        }
        same(Large.run(rounds), a + 31 * b + c);
    }

    @SuppressWarnings("unchecked")
    private void plugin() throws Exception {
        final byte[] code;
        try (java.io.InputStream in = getAssets().open("plugin.dex")) {
            code = in.readAllBytes();
        }
        final File file = new File(getCodeCacheDir(), "plugin.dex");
        try (FileOutputStream out = new FileOutputStream(file)) {
            out.write(code);
        }
        for (ClassLoader loader : new ClassLoader[] {new dalvik.system.DexClassLoader(file.getPath(), null, null, getClassLoader()),
                new dalvik.system.InMemoryDexClassLoader(java.nio.ByteBuffer.wrap(code), getClassLoader())}) {
            final Class<?> plugin = loader.loadClass("axrb.plugin.Plugin");
            same(plugin.getClassLoader(), loader);
            same(((java.util.function.Supplier<String>) plugin.getDeclaredConstructor().newInstance()).get(), "from the plugin, not from the app");
        }
        fails(ClassNotFoundException.class, () -> getClassLoader().loadClass("axrb.plugin.Plugin"));
    }

    private void web() throws Exception {
        final StringBuffer events = new StringBuffer();
        final CountDownLatch finished = new CountDownLatch(1);
        runOnUiThread(() -> {
            final WebView view = new WebView(this);
            view.getSettings().setJavaScriptEnabled(true);
            events.append(view.getSettings().getJavaScriptEnabled()).append(' ');
            view.setWebViewClient(new WebViewClient() {
                @Override
                public void onReceivedError(WebView v, WebResourceRequest request, WebResourceError error) {
                    events.append(request.getUrl().getHost()).append(error.getErrorCode()).append(' ');
                }

                @Override
                public void onPageFinished(WebView v, String url) {
                    events.append("finished");
                    finished.countDown();
                }
            });
            view.loadUrl("https://example.com/page");
        });
        same(finished.await(5, TimeUnit.SECONDS), true);
        same(events.toString(), "true example.com-6 finished");
        same(MimeTypeMap.getSingleton().getMimeTypeFromExtension(MimeTypeMap.getFileExtensionFromUrl("https://a.b/c.PNG?d=e.f")), "image/png");
        same(URLUtil.guessFileName("https://a.b/c/file.bin?x", null, null), "file.bin");
        same(URLUtil.isNetworkUrl("ftp://x") || !URLUtil.isHttpsUrl("HTTPS://x"), false);
        CookieManager.getInstance().setCookie("https://a.b/", "k=v; path=/");
        same(CookieManager.getInstance().getCookie("https://a.b/"), "k=v");
    }
}
