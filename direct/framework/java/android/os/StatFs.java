package android.os;

import android.system.ErrnoException;
import android.system.Os;
import android.system.StructStatVfs;

/** File system capacity of a guest path. */
public class StatFs {
    private StructStatVfs mStat;

    public StatFs(String path) {
        restat(path);
    }

    public void restat(String path) {
        try {
            Os.stat(path);  // statvfs answers for paths that do not exist as well
            mStat = Os.statvfs(path);
        } catch (ErrnoException e) {
            throw new IllegalArgumentException("Invalid path: " + path, e);
        }
    }

    public int getBlockSize() {
        return (int) mStat.f_frsize;
    }

    public long getBlockSizeLong() {
        return mStat.f_frsize;
    }

    public int getBlockCount() {
        return (int) mStat.f_blocks;
    }

    public long getBlockCountLong() {
        return mStat.f_blocks;
    }

    public int getFreeBlocks() {
        return (int) mStat.f_bfree;
    }

    public long getFreeBlocksLong() {
        return mStat.f_bfree;
    }

    public int getAvailableBlocks() {
        return (int) mStat.f_bavail;
    }

    public long getAvailableBlocksLong() {
        return mStat.f_bavail;
    }

    public long getFreeBytes() {
        return mStat.f_bfree * mStat.f_frsize;
    }

    public long getAvailableBytes() {
        return mStat.f_bavail * mStat.f_frsize;
    }

    public long getTotalBytes() {
        return mStat.f_blocks * mStat.f_frsize;
    }
}
