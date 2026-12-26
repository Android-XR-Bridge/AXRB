package axrb.test.platform;

import static axrb.test.platform.MainActivity.same;

import android.content.Context;
import java.io.File;
import java.io.FileInputStream;
import java.io.FileOutputStream;
import java.util.Arrays;

/** File.renameTo is rename(2) on Android: it replaces a file that is there. That is how many apps save. */
final class Renames {
    private Renames() {}

    static void run(Context context) throws Exception {
        final File dir = new File(context.getFilesDir(), "renames");
        delete(dir);
        same(dir.mkdir(), true);
        final File save = new File(dir, "save"), next = new File(dir, "save.new");
        for (int i = 1; i <= 3; i++) {
            write(next, "state " + i);
            same("save " + i + " " + next.renameTo(save), "save " + i + " true");
            same(read(save), "state " + i);
            same(next.exists(), false);
        }
        same(save.renameTo(save), true);
        same(read(save), "state 3");

        // What fails on Android too, without a change to either side.
        same(next.renameTo(save), false);
        same(read(save), "state 3");
        same(save.renameTo(new File(dir, "nowhere/save")), false);
        final File empty = new File(dir, "empty"), full = new File(dir, "full"), inside = new File(full, "inside");
        same(empty.mkdir() && full.mkdir(), true);
        write(inside, "x");
        same(save.renameTo(empty), false);
        same(empty.renameTo(save), false);
        same(empty.renameTo(full), false);
        same(full.renameTo(new File(full, "deeper")), false);
        same(read(save) + empty.isDirectory() + read(inside), "state 3truex");
        // A folder takes the place of an empty one.
        same(full.renameTo(empty), true);
        same(full.exists(), false);
        same(read(new File(empty, "inside")), "x");
        final String[] left = dir.list();
        Arrays.sort(left);
        same(Arrays.toString(left), "[empty, save]");
        delete(dir);
    }

    static void write(File file, String text) throws Exception {
        try (FileOutputStream out = new FileOutputStream(file)) {
            out.write(text.getBytes("UTF-8"));
        }
    }

    static String read(File file) throws Exception {
        try (FileInputStream in = new FileInputStream(file)) {
            final byte[] bytes = new byte[100];
            final int n = in.read(bytes);
            return new String(bytes, 0, Math.max(n, 0), "UTF-8");
        }
    }

    static void delete(File file) {
        final File[] files = file.listFiles();
        if (files != null) for (File f : files) delete(f);
        file.delete();
    }
}
