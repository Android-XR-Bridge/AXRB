package android.content.res;

import android.util.TypedValue;
import com.axrb.runtime.ResourceLocales;
import com.axrb.runtime.NativeCleaner;
import java.io.FileNotFoundException;
import java.io.IOException;
import java.io.InputStream;
import java.lang.ref.Cleaner;
import java.util.Objects;
import java.lang.ref.WeakReference;
import java.util.ArrayList;
import java.util.Arrays;
import java.util.Locale;
import java.util.WeakHashMap;

/**
 * Access to the process's resource tables and the application's assets/.
 * There is one set of tables per process (the runtime's framework package,
 * cookie 0, and the application's, cookie 1); every AssetManager instance
 * reads that set, which is what an application observes on Android too.
 *
 * Each instance has a configuration of its own, but the tables can be set to
 * one at a time. As long as all instances that are used have the same one,
 * which is so in most apps, a value is read without a lock. An instance with
 * another one sets the tables to it first, and holds a lock while it reads.
 */
public final class AssetManager implements AutoCloseable {
    public static final int ACCESS_UNKNOWN = 0;
    public static final int ACCESS_RANDOM = 1;
    public static final int ACCESS_STREAMING = 2;
    public static final int ACCESS_BUFFER = 3;

    /** TypedArray / native value layout. */
    static final int STYLE_NUM_ENTRIES = 7;
    static final int STYLE_TYPE = 0;
    static final int STYLE_DATA = 1;
    static final int STYLE_ASSET_COOKIE = 2;
    static final int STYLE_RESOURCE_ID = 3;
    static final int STYLE_CHANGING_CONFIGURATIONS = 4;
    static final int STYLE_DENSITY = 5;
    static final int STYLE_SOURCE_RESOURCE_ID = 6;

    public static final int COOKIE_FRAMEWORK = 0;
    public static final int COOKIE_APP = 1;

    private static AssetManager sSystem;

    private boolean open = true;

    /** What the values are chosen for; equal ones are the same object. Null: whatever the tables are set to. */
    private volatile Config mConfig;

    private static final Object sTables = new Object();
    private static final WeakHashMap<Config, WeakReference<Config>> sConfigs = new WeakHashMap<Config, WeakReference<Config>>();
    /** What the tables are set to. */
    private static volatile Config sSet;
    /** Counts up before and after the tables are set, so it is odd while they are. */
    private static volatile int sChanges;

    /** Hidden on Android. Every instance reads the process's packages. */
    public AssetManager() {}

    public static AssetManager getSystem() {
        synchronized (AssetManager.class) {
            if (sSystem == null) sSystem = new AssetManager();
            return sSystem;
        }
    }

    // --- assets/ -----------------------------------------------------------------

    public InputStream open(String fileName) throws IOException {
        return open(fileName, ACCESS_STREAMING);
    }

    public InputStream open(String fileName, int accessMode) throws IOException {
        if (fileName == null) throw new NullPointerException("fileName");
        ensureOpen();
        long[] stream = new long[2];
        byte[] data = nativeOpenAsset(fileName, stream);
        if (data != null) return new AssetInputStream(data);
        if (stream[0] == 0) throw new FileNotFoundException(fileName);
        return new AssetInputStream(stream[0], stream[1]);
    }

    /** An uncompressed asset as (descriptor of the APK, offset, length). */
    public AssetFileDescriptor openFd(String fileName) throws IOException {
        if (fileName == null) throw new NullPointerException("fileName");
        ensureOpen();
        return descriptor(fileName, nativeOpenAssetFd(fileName));
    }

    private static AssetFileDescriptor descriptor(String fileName, long[] r) throws IOException {
        if (r == null) throw new FileNotFoundException(fileName);
        if (r[0] < 0) {
            throw new FileNotFoundException("This file can not be opened as a file descriptor; it is probably compressed");
        }
        return new AssetFileDescriptor(android.os.ParcelFileDescriptor.adoptFd((int) r[0]), r[1], r[2]);
    }

    public AssetFileDescriptor openNonAssetFd(String fileName) throws IOException {
        if (fileName == null) throw new NullPointerException("fileName");
        ensureOpen();
        return descriptor(fileName, nativeOpenNonAssetFd(fileName));
    }

    public AssetFileDescriptor openNonAssetFd(int cookie, String fileName) throws IOException {
        return openNonAssetFd(fileName);
    }

    public String[] list(String path) throws IOException {
        if (path == null) throw new NullPointerException("path");
        ensureOpen();
        return nativeList(path);
    }

    /** Hidden: a file of a package other than assets/ (res/drawable/x.png). */
    public InputStream openNonAsset(int cookie, String fileName) throws IOException {
        ensureOpen();
        return new AssetInputStream(nativeOpenNonAsset(cookie, fileName));
    }

    public InputStream openNonAsset(String fileName) throws IOException {
        return openNonAsset(COOKIE_APP, fileName);
    }

    byte[] readNonAsset(int cookie, String fileName) throws IOException {
        ensureOpen();
        return nativeOpenNonAsset(cookie, fileName);
    }

    /** Hidden: parser over the compiled XML file `fileName` of package `cookie`. */
    public XmlResourceParser openXmlResourceParser(int cookie, String fileName) throws IOException {
        return openXmlBlock(cookie, fileName).newParser();
    }

    public XmlResourceParser openXmlResourceParser(String fileName) throws IOException {
        return openXmlResourceParser(COOKIE_APP, fileName);
    }

    XmlBlock openXmlBlock(int cookie, String fileName) throws IOException {
        ensureOpen();
        Object[] parts;
        try {
            parts = nativeOpenXmlBlock(cookie, fileName);
        } catch (RuntimeException e) {
            throw e;
        }
        return new XmlBlock(parts, fileName);
    }

    @Override
    public void close() {
        // Android keeps the system AssetManager open for the process lifetime too.
    }

    private void ensureOpen() {
        if (!open) throw new RuntimeException("AssetManager has been finalized!");
    }

    // --- resource values ---------------------------------------------------------------

    /**
     * For a read without the lock: the state of the tables, or -1 if they are set to another configuration. What was
     * read counts only if sChanges is still this afterwards; so does an exception, as a value and what it refers to can
     * then be from two configurations.
     */
    private int unlocked() {
        final int changes = sChanges;
        final Config own = mConfig;
        return (changes & 1) == 0 && (own == null || own == sSet) ? changes : -1;
    }

    /** With the lock held: sets the tables to this instance's configuration. */
    private void select() {
        final Config own = mConfig;
        if (own == null || own == sSet) return;
        sChanges++;
        own.set();
        sSet = own;
        sChanges++;
    }

    /** Fills `outValue` for `resId`; false if the resource does not exist. */
    boolean getResourceValue(int resId, int densityDpi, TypedValue outValue, boolean resolveRefs) {
        int[] v = new int[STYLE_NUM_ENTRIES];
        final int state = unlocked();
        boolean found = false;
        try {
            found = state >= 0 && nativeGetResourceValue(resId, densityDpi, resolveRefs, v);
        } catch (RuntimeException e) {
            if (state == sChanges) throw e;
        }
        if (state != sChanges) {
            synchronized (sTables) {
                select();
                found = nativeGetResourceValue(resId, densityDpi, resolveRefs, v);
            }
        }
        if (!found) return false;
        fillValue(v, 0, outValue);
        return true;
    }

    void fillValue(int[] v, int off, TypedValue outValue) {
        outValue.type = v[off + STYLE_TYPE];
        outValue.data = v[off + STYLE_DATA];
        outValue.assetCookie = v[off + STYLE_ASSET_COOKIE];
        outValue.resourceId = v[off + STYLE_RESOURCE_ID];
        outValue.changingConfigurations = v[off + STYLE_CHANGING_CONFIGURATIONS];
        outValue.density = v[off + STYLE_DENSITY];
        outValue.sourceResourceId = v[off + STYLE_SOURCE_RESOURCE_ID];
        outValue.string = outValue.type == TypedValue.TYPE_STRING
                ? getPooledStringForCookie(outValue.assetCookie, outValue.data) : null;
    }

    CharSequence getPooledStringForCookie(int cookie, int index) {
        return cookie < 0 ? null : nativeGetPooledString(cookie, index);
    }

    /** Hidden: [specFlags, count, (key, type, data, cookie)*] or null if not a bag. */
    int[] getBag(int resId) {
        // Always with the lock: nativeGetBag reads a list that the native code throws away when the tables are set.
        synchronized (sTables) {
            select();
            return nativeGetBag(resId);
        }
    }

    String getResourceName(int resId) {
        return nativeGetResourceName(resId);
    }

    int getResourceIdentifier(String name, String defType, String defPackage) {
        return nativeGetIdentifier(name, defType, defPackage);
    }

    static int createTheme(int[] styles) {
        return nativeThemeCreate(styles);
    }

    boolean getThemeValue(int theme, int attr, TypedValue outValue, boolean resolveRefs) {
        int[] v = new int[STYLE_NUM_ENTRIES];
        final int state = unlocked();
        boolean found = false;
        try {
            found = state >= 0 && nativeThemeGetAttribute(theme, attr, resolveRefs, v);
        } catch (RuntimeException e) {
            if (state == sChanges) throw e;
        }
        if (state != sChanges) {
            synchronized (sTables) {
                select();
                found = nativeThemeGetAttribute(theme, attr, resolveRefs, v);
            }
        }
        if (!found) return false;
        fillValue(v, 0, outValue);
        return true;
    }

    void applyStyle(int theme, int[] xmlIds, int[] xmlTypes, int[] xmlData, int styleType, int styleData,
            int defStyleAttr, int defStyleRes, int[] attrs, int[] outData, int[] outIndices) {
        final int state = unlocked();
        if (state >= 0) {
            try {
                nativeApplyStyle(theme, xmlIds, xmlTypes, xmlData, styleType, styleData, defStyleAttr, defStyleRes, attrs,
                        outData, outIndices);
                if (state == sChanges) return;
            } catch (RuntimeException e) {
                if (state == sChanges) throw e;
            }
        }
        synchronized (sTables) {
            select();
            nativeApplyStyle(theme, xmlIds, xmlTypes, xmlData, styleType, styleData, defStyleAttr, defStyleRes, attrs,
                    outData, outIndices);
        }
    }

    void retrieveAttributes(int[] xmlIds, int[] xmlTypes, int[] xmlData, int[] attrs, int[] outData, int[] outIndices) {
        final int state = unlocked();
        if (state >= 0) {
            try {
                nativeRetrieveAttributes(xmlIds, xmlTypes, xmlData, attrs, outData, outIndices);
                if (state == sChanges) return;
            } catch (RuntimeException e) {
                if (state == sChanges) throw e;
            }
        }
        synchronized (sTables) {
            select();
            nativeRetrieveAttributes(xmlIds, xmlTypes, xmlData, attrs, outData, outIndices);
        }
    }

    /** The languages there are values for, as language tags. */
    public String[] getLocales() {
        return languages(nativeGetLocales(false));
    }

    /** Hidden: those of the app alone. */
    public String[] getNonSystemLocales() {
        return languages(nativeGetLocales(true));
    }

    private static String[] languages(String[] names) {
        final ArrayList<String> languages = new ArrayList<String>();
        for (String name : names) {
            if (!name.isEmpty()) languages.add(name.equals("tl") || name.startsWith("tl-") ? "fil" + name.substring(2) : name);
        }
        return languages.toArray(new String[0]);
    }

    /** The values of nativeSetConfiguration, in its order, without the locale. */
    void setConfiguration(Locale locale, int... values) {
        final Config config = new Config(locale, values);
        synchronized (sTables) {
            final WeakReference<Config> same = sConfigs.get(config);
            final Config known = same != null ? same.get() : null;
            if (known == null) sConfigs.put(config, new WeakReference<Config>(config));
            mConfig = known != null ? known : config;
        }
    }

    private static final class Config {
        private final Locale locale;
        private final int[] v;
        private int[] ranks;

        Config(Locale locale, int[] values) {
            this.locale = locale;
            v = values;
        }

        void set() {
            if (ranks == null) ranks = ResourceLocales.rank(locale, nativeGetLocales(false));
            nativeSetConfiguration(v[0], v[1], ranks, v[2], v[3], v[4], v[5], v[6], v[7], v[8], v[9], v[10], v[11], v[12],
                    v[13], v[14], v[15], v[16]);
        }

        @Override
        public boolean equals(Object o) {
            return o instanceof Config && locale.equals(((Config) o).locale) && Arrays.equals(v, ((Config) o).v);
        }

        @Override
        public int hashCode() {
            return Arrays.hashCode(v) * 31 + locale.hashCode();
        }
    }

    public final class AssetInputStream extends InputStream {
        private static final int PIECE = 16 * 1024;

        /** Where native code reads a large file, piece by piece; 0 when `piece` is all of the file. */
        private final long stream;
        private final Cleaner.Cleanable cleanable;
        private final long length;
        /** The file's bytes from `start` on, `count` of them, of which the next one is at `next`. Null when closed. */
        private byte[] piece;
        private long start;
        private int next;
        private int count;
        private long mark;

        AssetInputStream(byte[] data) {
            stream = 0;
            cleanable = null;
            length = data.length;
            piece = data;
            count = data.length;
        }

        AssetInputStream(long stream, long length) {
            this.stream = stream;
            this.length = length;
            piece = new byte[PIECE];
            cleanable = NativeCleaner.register(this, stream, 128 * 1024, AssetManager::nativeCloseAsset);
        }

        @Override
        public synchronized int read() throws IOException {
            ensureOpen();
            return next < count || fetch() ? piece[next++] & 0xff : -1;
        }

        /** Less than `len` bytes only at the end of the file, which some callers rely on. */
        @Override
        public synchronized int read(byte[] b, int off, int len) throws IOException {
            ensureOpen();
            Objects.checkFromIndexSize(off, len, b.length);
            int done = 0;
            while (done < len) {
                if (next == count && stream != 0 && len - done >= PIECE) {  // not by way of `piece`
                    final int n = nativeReadAsset(stream, position(), b, off + done, len - done);
                    moveTo(position() + n);
                    done += n;
                    break;
                }
                if (next == count && !fetch()) break;
                final int n = Math.min(count - next, len - done);
                System.arraycopy(piece, next, b, off + done, n);
                next += n;
                done += n;
            }
            return done > 0 || len == 0 ? done : -1;
        }

        @Override
        public synchronized long skip(long n) {
            ensureOpen();
            final long skipped = Math.max(0, Math.min(n, length - position()));
            moveTo(position() + skipped);
            return skipped;
        }

        @Override
        public synchronized int available() {
            ensureOpen();
            return (int) Math.min(length - position(), Integer.MAX_VALUE);
        }

        @Override
        public boolean markSupported() {
            return true;
        }

        @Override
        public synchronized void mark(int readlimit) {
            ensureOpen();
            mark = position();
        }

        @Override
        public synchronized void reset() {
            ensureOpen();
            moveTo(mark);
        }

        @Override
        public synchronized void close() {
            piece = null;
            if (cleanable != null) cleanable.clean();
        }

        private void ensureOpen() {
            if (piece == null) throw new IllegalStateException("AssetInputStream is closed");
        }

        private long position() {
            return start + next;
        }

        private void moveTo(long position) {
            if (position >= start && position <= start + count) {
                next = (int) (position - start);
            } else {
                start = position;
                next = count = 0;
            }
        }

        /** Replaces the piece, which is used up, by the one after it. False at the end. */
        private boolean fetch() throws IOException {
            if (stream == 0) return false;
            start += count;
            next = count = 0;
            count = nativeReadAsset(stream, start, piece, 0, piece.length);
            return count > 0;
        }
    }

    /**
     * The entry assets/<name> of the application APK. Of a large one null, and in `stream` the
     * native stream and the length; null and nothing there if the entry is absent.
     */
    private static native byte[] nativeOpenAsset(String name, long[] stream);

    /** Reads as many of `len` bytes as there are from `position` on. */
    private static native int nativeReadAsset(long stream, long position, byte[] b, int off, int len)
            throws IOException;

    private static native void nativeCloseAsset(long stream);

    private static native String[] nativeList(String path);

    /** {fd, offset, length}; fd -1 if the asset is compressed; null if absent. */
    private static native long[] nativeOpenAssetFd(String name);

    /** Of a file of the app's package outside assets/. */
    private static native long[] nativeOpenNonAssetFd(String name);

    /** The names of the languages, "" for values without one. app: those of the app alone, else all. */
    private static native String[] nativeGetLocales(boolean app);

    /** localeRanks: ResourceLocales.rank for all of nativeGetLocales. */
    private static native void nativeSetConfiguration(int mcc, int mnc, int[] localeRanks, int orientation,
            int touchscreen, int density, int keyboard, int keyboardHidden, int navigation, int screenWidth,
            int screenHeight, int smallestScreenWidthDp, int screenWidthDp, int screenHeightDp, int screenLayout,
            int uiMode, int colorMode, int majorVersion);

    private static native boolean nativeGetResourceValue(int resId, int density, boolean resolve, int[] out);

    private static native int[] nativeGetBag(int resId);

    private static native String nativeGetResourceName(int resId);

    private static native int nativeGetIdentifier(String name, String defType, String defPackage);

    private static native String nativeGetPooledString(int cookie, int index);

    private static native int nativeThemeCreate(int[] styles);

    private static native boolean nativeThemeGetAttribute(int theme, int attr, boolean resolve, int[] out);

    private static native void nativeApplyStyle(int theme, int[] xmlIds, int[] xmlTypes, int[] xmlData,
            int styleType, int styleData, int defStyleAttr, int defStyleRes, int[] attrs, int[] outData,
            int[] outIndices);

    private static native void nativeRetrieveAttributes(int[] xmlIds, int[] xmlTypes, int[] xmlData, int[] attrs,
            int[] outData, int[] outIndices);

    private static native byte[] nativeOpenNonAsset(int cookie, String path);

    private static native Object[] nativeOpenXmlBlock(int cookie, String path);
}
