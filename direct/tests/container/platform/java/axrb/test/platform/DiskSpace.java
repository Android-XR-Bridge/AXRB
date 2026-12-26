package axrb.test.platform;

import static axrb.test.platform.MainActivity.fails;
import static axrb.test.platform.MainActivity.same;

import android.content.Context;
import android.os.Environment;
import android.os.StatFs;
import java.io.File;

/** StatFs: how much room there is, as applications ask before they download something. */
final class DiskSpace {
    private DiskSpace() {}

    static void run(Context context) {
        final File[] places = {context.getFilesDir(), context.getCacheDir(), context.getExternalFilesDir(null), context.getExternalCacheDir(),
                Environment.getDataDirectory(), Environment.getRootDirectory(), Environment.getExternalStorageDirectory(),
                new File("/"), new File(context.getPackageCodePath())};
        for (File place : places) {
            final StatFs s = new StatFs(place.getPath());
            final long block = s.getBlockSizeLong(), total = s.getTotalBytes(), free = s.getFreeBytes(), available = s.getAvailableBytes();
            same(place + " " + (block >= 512 && total > 0 && available > 0 && available <= free && free < total), place + " true");
            same(total + " " + free + " " + available, s.getBlockCountLong() * block + " " + s.getFreeBlocksLong() * block + " " + s.getAvailableBlocksLong() * block);
            same(s.getBlockSize() + " " + s.getBlockCount() + " " + s.getFreeBlocks() + " " + s.getAvailableBlocks(),
                    block + " " + (int) s.getBlockCountLong() + " " + (int) s.getFreeBlocksLong() + " " + (int) s.getAvailableBlocksLong());
        }
        // java.io.File agrees, but for what was written in between.
        for (File place : new File[] {context.getFilesDir(), context.getExternalFilesDir(null)}) {
            final StatFs s = new StatFs(place.getPath());
            final long total = place.getTotalSpace(), usable = place.getUsableSpace();
            same(place + " " + total + " " + (Math.abs(usable - s.getAvailableBytes()) < 1L << 30), place + " " + s.getTotalBytes() + " true");
        }
        final StatFs s = new StatFs("/data");
        s.restat("/");
        same(s.getAvailableBytes() > 0, true);
        for (String path : new String[] {"/none", "", context.getFilesDir() + "/none"}) fails(IllegalArgumentException.class, () -> new StatFs(path));
    }
}
