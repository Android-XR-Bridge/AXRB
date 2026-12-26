package android.os;

import android.util.Log;
import com.axrb.runtime.OsHost;
import java.io.File;
import java.lang.ref.WeakReference;
import java.nio.ByteBuffer;
import java.nio.ByteOrder;
import java.nio.charset.StandardCharsets;
import java.util.Arrays;
import java.util.HashMap;
import java.util.List;

/** Tells of changes to files: inotify (src/file_watch.cpp), read by one thread for all observers, as in Android. */
public abstract class FileObserver {
    public static final int ACCESS = 0x00000001;
    public static final int MODIFY = 0x00000002;
    public static final int ATTRIB = 0x00000004;
    public static final int CLOSE_WRITE = 0x00000008;
    public static final int CLOSE_NOWRITE = 0x00000010;
    public static final int OPEN = 0x00000020;
    public static final int MOVED_FROM = 0x00000040;
    public static final int MOVED_TO = 0x00000080;
    public static final int CREATE = 0x00000100;
    public static final int DELETE = 0x00000200;
    public static final int DELETE_SELF = 0x00000400;
    public static final int MOVE_SELF = 0x00000800;
    public static final int ALL_EVENTS = 0x00000fff;

    private static final String LOG_TAG = "FileObserver";

    private static final class ObserverThread extends Thread {
        private final HashMap<Integer, WeakReference<FileObserver>> mObservers = new HashMap<>();
        private final long mFd = OsHost.call(26, 0L);  // inotify_init1

        ObserverThread() {
            super("FileObserver");
            setDaemon(true);
        }

        @Override
        public void run() {
            final byte[] events = new byte[4096];
            for (;;) {
                final int count = (int) OsHost.call(63, mFd, events, (long) events.length);  // read
                if (count == -4) continue;  // EINTR
                if (count < 0) {
                    Log.e(LOG_TAG, "cannot read events: " + OsHost.strerror(-count));
                    return;
                }
                // struct inotify_event { int wd; uint32_t mask, cookie, len; char name[]; }
                final ByteBuffer in = ByteBuffer.wrap(events, 0, count).order(ByteOrder.LITTLE_ENDIAN);
                while (in.remaining() >= 16) {
                    final int descriptor = in.getInt(), mask = in.getInt();
                    in.getInt();
                    final int size = in.getInt(), begin = in.position();
                    int end = begin;
                    while (end < begin + size && events[end] != 0) end++;
                    in.position(begin + size);
                    onEvent(descriptor, mask, size == 0 ? null : new String(events, begin, end - begin, StandardCharsets.UTF_8));
                }
            }
        }

        int[] startWatching(List<File> files, int mask, FileObserver observer) {
            final int[] descriptors = new int[files.size()];
            // An event may come before the call returns.
            synchronized (mObservers) {
                for (int i = 0; i < descriptors.length; i++) {
                    descriptors[i] = (int) OsHost.call(27, mFd, files.get(i).getAbsolutePath(), (long) mask);  // inotify_add_watch
                    if (descriptors[i] >= 0) mObservers.put(descriptors[i], new WeakReference<>(observer));
                }
            }
            return descriptors;
        }

        void stopWatching(int[] descriptors) {
            for (int descriptor : descriptors)
                if (descriptor >= 0) OsHost.call(28, mFd, (long) descriptor);  // inotify_rm_watch
        }

        private void onEvent(int descriptor, int mask, String path) {
            FileObserver observer = null;
            synchronized (mObservers) {
                final WeakReference<FileObserver> reference = mObservers.get(descriptor);
                if (reference != null) {
                    observer = reference.get();
                    if (observer == null) mObservers.remove(descriptor);
                }
            }
            if (observer == null) return;
            try {
                observer.onEvent(mask, path);
            } catch (Throwable e) {
                Log.wtf(LOG_TAG, "Unhandled exception in FileObserver " + observer, e);
            }
        }
    }

    /** Made with the first observer that starts. */
    private static ObserverThread sThread;

    private static synchronized ObserverThread thread() {
        if (sThread == null) {
            sThread = new ObserverThread();
            sThread.start();
        }
        return sThread;
    }

    private final List<File> mFiles;
    private final int mMask;
    private int[] mDescriptors;

    @Deprecated
    public FileObserver(String path) {
        this(new File(path));
    }

    public FileObserver(File file) {
        this(Arrays.asList(file));
    }

    public FileObserver(List<File> files) {
        this(files, ALL_EVENTS);
    }

    @Deprecated
    public FileObserver(String path, int mask) {
        this(new File(path), mask);
    }

    public FileObserver(File file, int mask) {
        this(Arrays.asList(file), mask);
    }

    public FileObserver(List<File> files, int mask) {
        mFiles = files;
        mMask = mask;
    }

    @Override
    protected void finalize() {
        stopWatching();
    }

    public void startWatching() {
        if (mDescriptors == null) mDescriptors = thread().startWatching(mFiles, mMask, this);
    }

    public void stopWatching() {
        if (mDescriptors == null) return;
        thread().stopWatching(mDescriptors);
        mDescriptors = null;
    }

    public abstract void onEvent(int event, String path);
}
