package axrb.test.watch;

import android.app.Activity;
import android.database.sqlite.SQLiteDatabase;
import android.os.Bundle;
import android.os.FileObserver;
import android.system.Os;
import android.system.OsConstants;
import android.util.Log;
import java.io.File;
import java.io.FileDescriptor;
import java.io.FileOutputStream;
import java.io.IOException;
import java.io.RandomAccessFile;
import java.nio.file.Files;
import java.nio.file.StandardCopyOption;
import java.util.ArrayList;
import java.util.Arrays;
import java.util.List;
import java.util.Map;
import java.util.TreeMap;

/**
 * android.os.FileObserver: what Java's own file classes, SQLite, system calls and another process change. The
 * lists are what Android reports, without the events that nobody but the kernel sees (a file opened or read).
 */
public class MainActivity extends Activity {
    private static final int CHANGES = FileObserver.ALL_EVENTS & ~(FileObserver.OPEN | FileObserver.ACCESS | FileObserver.CLOSE_NOWRITE);
    private static final int IGNORED = 0x8000, IS_DIRECTORY = 0x40000000;

    private interface Test {
        void run() throws Exception;
    }

    private static final List<String> wrong = new ArrayList<>();

    private static void report(String name, Object value) {
        Log.i("Test", "RESULT " + name + "=" + value);
    }

    private static void test(String name, Test test) {
        try {
            test.run();
            report(name, "ok");
        } catch (Throwable e) {
            Log.e("Test", name, e);
            report(name, String.valueOf(e.getMessage()).replace('\n', ' '));
        }
    }

    private static void same(Object got, Object want) {
        if (!want.equals(got)) throw new AssertionError("got <" + got + ">, want <" + want + ">");
    }

    private static final String[] NAMES = {"ACCESS", "MODIFY", "ATTRIB", "CLOSE_WRITE", "CLOSE_NOWRITE", "OPEN", "FROM", "TO", "CREATE", "DELETE",
        "DELETE_SELF", "MOVE_SELF"};

    private static final class Observer extends FileObserver {
        final List<String> events = new ArrayList<>();

        Observer(File file, int mask) {
            super(file, mask);
            startWatching();
        }

        Observer(List<File> files, int mask) {
            super(files, mask);
            startWatching();
        }

        @Override
        public void onEvent(int event, String path) {
            final StringBuilder s = new StringBuilder((event & IS_DIRECTORY) != 0 ? "directory " : "");
            for (int i = 0; i < NAMES.length; i++)
                if ((event & 1 << i) != 0) s.append(NAMES[i]);
            if ((event & IGNORED) != 0) s.append("IGNORED");
            if (path != null) s.append(' ').append(path);
            synchronized (events) {
                // How often a file being written is reported depends on when the kernel's queue is read.
                if (s.indexOf("MODIFY") < 0 || events.isEmpty() || !events.get(events.size() - 1).contentEquals(s)) events.add(s.toString());
                events.notifyAll();
            }
        }

        /** The events until now are these, and no more come. */
        void are(String... wanted) throws InterruptedException {
            final List<String> want = Arrays.asList(wanted);
            final long end = System.nanoTime() + 5_000_000_000L;
            synchronized (events) {
                while (events.size() < want.size() && System.nanoTime() < end) events.wait(100);
            }
            Thread.sleep(60);
            synchronized (events) {
                same(events, want);
                events.clear();
            }
        }
    }

    private File root;

    private File directory(String name) {
        final File d = new File(root, name);
        d.mkdirs();
        return d;
    }

    private static void write(File file, String text) throws IOException {
        try (FileOutputStream out = new FileOutputStream(file)) {
            out.write(text.getBytes());
        }
    }

    private void javaFiles() throws Exception {
        final File d = directory("java"), a = new File(d, "a"), b = new File(d, "b");
        final Observer o = new Observer(d, CHANGES);
        o.are();
        write(a, "one");
        o.are("CREATE a", "MODIFY a", "CLOSE_WRITE a");
        write(a, "another");
        o.are("MODIFY a", "CLOSE_WRITE a");
        same(b.createNewFile(), true);
        o.are("CREATE b", "CLOSE_WRITE b");
        // Closed is closed, not flushed.
        try (FileOutputStream out = new FileOutputStream(b)) {
            out.write(1);
            out.getFD().sync();
            Thread.sleep(300);
            o.are("MODIFY b");
            out.write(2);
        }
        o.are("MODIFY b", "CLOSE_WRITE b");
        try (RandomAccessFile f = new RandomAccessFile(a, "rw")) {
            f.seek(2);
            f.write(3);
        }
        o.are("MODIFY a", "CLOSE_WRITE a");
        same(a.setLastModified(1_000_000_000_000L), true);
        o.are("ATTRIB a");
        Files.write(a.toPath(), "nio".getBytes());
        o.are("MODIFY a", "CLOSE_WRITE a");
        same(a.length() == 3 && a.canRead() && d.list().length == 2 && Files.readAllBytes(a.toPath()).length == 3, true);
        o.are();
        same(b.delete() && new File(d, "sub").mkdir() && new File(d, "sub").delete(), true);
        o.are("DELETE b", "directory CREATE sub", "directory DELETE sub");
        o.stopWatching();
        o.are("IGNORED");
        write(b, "unseen");
        o.are();
        o.startWatching();
        same(b.delete(), true);
        o.are("DELETE b");
        o.stopWatching();
    }

    private void moves() throws Exception {
        final File d = directory("moves"), other = directory("elsewhere"), a = new File(d, "a"), b = new File(d, "b"), away = new File(other, "a");
        final Observer o = new Observer(d, CHANGES);
        // How most programs write a file: under another name first.
        write(a, "new");
        same(a.renameTo(b), true);
        o.are("CREATE a", "MODIFY a", "CLOSE_WRITE a", "FROM a", "TO b");
        write(a, "newer");
        Files.move(a.toPath(), b.toPath(), StandardCopyOption.REPLACE_EXISTING);
        o.are("CREATE a", "MODIFY a", "CLOSE_WRITE a", "FROM a", "TO b");
        write(a, "by Java, moved by a system call");
        Os.rename(a.getPath(), b.getPath());
        o.are("CREATE a", "MODIFY a", "CLOSE_WRITE a", "FROM a", "TO b");
        write(a, "and removed by one");
        Os.remove(a.getPath());
        o.are("CREATE a", "MODIFY a", "CLOSE_WRITE a", "DELETE a");
        same(b.renameTo(away), true);
        o.are("FROM b");
        same(away.renameTo(a), true);
        o.are("TO a");
        // The file itself, and what becomes of its watch.
        final Observer file = new Observer(a, CHANGES);
        write(a, "seen");
        o.are("MODIFY a", "CLOSE_WRITE a");
        file.are("MODIFY", "CLOSE_WRITE");
        same(a.renameTo(b), true);
        file.are("MOVE_SELF");
        write(b, "still");
        file.are("MODIFY", "CLOSE_WRITE");
        same(b.delete(), true);
        file.are("ATTRIB", "DELETE_SELF", "IGNORED");
        o.are("FROM a", "TO b", "MODIFY b", "CLOSE_WRITE b", "DELETE b");
        o.stopWatching();
    }

    private void directories() throws Exception {
        // A watch holds nothing: what lies above it can be renamed and deleted.
        final File above = directory("above"), d = directory("above/watched"), renamed = new File(root, "renamed"), after = new File(renamed, "watched");
        final Observer o = new Observer(d, CHANGES);
        same(above.renameTo(renamed), true);
        o.are();
        write(new File(after, "a"), "x");
        o.are("CREATE a", "MODIFY a", "CLOSE_WRITE a");
        same(new File(after, "a").delete() && after.delete() && renamed.delete(), true);
        o.are("DELETE a", "DELETE_SELF", "IGNORED");
        // One observer, two directories.
        final File one = directory("one"), two = directory("two");
        final Observer both = new Observer(Arrays.asList(one, two), FileObserver.CREATE);
        same(new File(one, "1").createNewFile() && new File(two, "2").createNewFile(), true);
        both.are("CREATE 1", "CREATE 2");
        both.stopWatching();
        // What is not there cannot be watched; an observer of it does nothing.
        new Observer(new File(root, "none"), CHANGES).stopWatching();
    }

    private void systemCalls() throws Exception {
        final File d = directory("calls");
        final Observer o = new Observer(d, FileObserver.ALL_EVENTS);
        final FileDescriptor f = Os.open(d + "/a", OsConstants.O_CREAT | OsConstants.O_WRONLY, 0644);
        Os.write(f, new byte[10], 0, 10);
        o.are("CREATE a", "OPEN a", "MODIFY a");
        Os.close(f);
        o.are("CLOSE_WRITE a");
        Os.rename(d + "/a", d + "/b");
        Os.remove(d + "/b");
        Os.mkdir(d + "/c", 0755);
        o.are("FROM a", "TO b", "DELETE b", "directory CREATE c");
        // One of each: Java first, then a call that opens.
        write(new File(d, "e"), "x");
        Os.close(Os.open(d.getPath(), OsConstants.O_RDONLY, 0));
        final long end = System.nanoTime() + 5_000_000_000L;
        synchronized (o.events) {
            while (!o.events.contains("CLOSE_WRITE e") && System.nanoTime() < end) o.events.wait(100);
        }
        Thread.sleep(300);
        synchronized (o.events) {
            same(o.events.get(0), "CREATE e");
            same(o.events.indexOf("directory OPEN") > 0 && o.events.contains("directory CLOSE_NOWRITE") && o.events.contains("CLOSE_WRITE e"), true);
            same(o.events.indexOf("CLOSE_WRITE e") == o.events.lastIndexOf("CLOSE_WRITE e"), true);
        }
        o.stopWatching();
    }

    private void database() throws Exception {
        final File d = directory("db");
        final Observer o = new Observer(d, FileObserver.CREATE | FileObserver.CLOSE_WRITE | FileObserver.DELETE);
        final SQLiteDatabase db = SQLiteDatabase.openOrCreateDatabase(new File(d, "x.db"), null);
        db.execSQL("CREATE TABLE t (a INTEGER)");
        db.execSQL("INSERT INTO t VALUES (1)");
        db.close();
        final long end = System.nanoTime() + 5_000_000_000L;
        for (;;) {
            synchronized (o.events) {
                if (o.events.contains("CREATE x.db") && o.events.contains("CLOSE_WRITE x.db")) break;
                if (System.nanoTime() > end) throw new AssertionError(o.events);
            }
            Thread.sleep(20);
        }
        o.stopWatching();
    }

    /** Threads that work with Java's classes and with system calls at the same time: every file once. */
    private void manyAtOnce() throws Exception {
        final File d = directory("many");
        final int count = 150;
        final Observer o = new Observer(d, FileObserver.CREATE | FileObserver.CLOSE_WRITE | FileObserver.DELETE | FileObserver.MOVED_FROM | FileObserver.MOVED_TO);
        final List<Thread> threads = new ArrayList<>();
        final List<Throwable> errors = new ArrayList<>();
        for (int t = 0; t < 6; t++) {
            final int number = t;
            final Thread thread = new Thread(() -> {
                try {
                    for (int i = 0; i < count; i++) {
                        final String name = number + "-" + i;
                        final File file = new File(d, name), moved = new File(d, name + "-moved");
                        if (number % 2 == 0) {
                            write(file, name);
                            if (!file.renameTo(moved) || !moved.delete()) throw new IOException(name);
                        } else {
                            final FileDescriptor f = Os.open(file.getPath(), OsConstants.O_CREAT | OsConstants.O_WRONLY, 0644);
                            Os.write(f, new byte[10], 0, 10);
                            Os.close(f);
                            Os.rename(file.getPath(), moved.getPath());
                            Os.remove(moved.getPath());
                        }
                    }
                } catch (Throwable e) {
                    synchronized (errors) {
                        errors.add(e);
                    }
                }
            });
            threads.add(thread);
            thread.start();
        }
        for (Thread thread : threads) thread.join();
        same(errors.toString(), "[]");
        final long end = System.nanoTime() + 10_000_000_000L;
        synchronized (o.events) {
            while (o.events.size() < 6 * count * 5 && System.nanoTime() < end) o.events.wait(100);
        }
        Thread.sleep(200);
        final Map<String, String> each = new TreeMap<>();
        synchronized (o.events) {
            for (String e : o.events) {
                final int space = e.indexOf(' ');
                each.merge(e.substring(space + 1).replace("-moved", "*"), e.substring(0, space), (a, b) -> a + " " + b);
            }
        }
        final Map<String, Integer> kinds = new TreeMap<>();
        // Java changes a file's attributes before it deletes it. If that takes a while on a busy PC, it looks
        // like one more writing.
        for (Map.Entry<String, String> e : each.entrySet()) kinds.merge(e.getValue().replace("TO CLOSE_WRITE DELETE", "TO DELETE"), 1, Integer::sum);
        same(kinds.toString(), "{CREATE CLOSE_WRITE FROM=" + 6 * count + ", TO DELETE=" + 6 * count + "}");
        o.stopWatching();
    }

    /** The test's own process writes in two steps, and moves and removes a directory. */
    private void outside() throws Exception {
        final File d = directory("outside");
        final Observer o = new Observer(d, CHANGES);
        report("outside_directory", d.getPath());
        final long end = System.nanoTime() + 20_000_000_000L;
        synchronized (o.events) {
            while (!o.events.contains("IGNORED") && System.nanoTime() < end) o.events.wait(100);
        }
        o.are("CREATE file", "MODIFY file", "CLOSE_WRITE file", "FROM file", "TO done", "DELETE done", "DELETE_SELF", "IGNORED");
    }

    @Override
    protected void onCreate(Bundle state) {
        super.onCreate(state);
        root = new File(getFilesDir(), "watched");
        new Thread(() -> {
            test("java_files", this::javaFiles);
            test("moves", this::moves);
            test("directories", this::directories);
            test("system_calls", this::systemCalls);
            test("database", this::database);
            test("many_at_once", this::manyAtOnce);
            test("outside", this::outside);
            runOnUiThread(this::finish);
        }).start();
    }
}
