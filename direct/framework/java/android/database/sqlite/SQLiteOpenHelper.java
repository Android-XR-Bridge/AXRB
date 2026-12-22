package android.database.sqlite;

import android.content.Context;
import android.database.DatabaseErrorHandler;
import android.util.Log;
import java.io.File;

/** Opens an app's database, creating and upgrading it as its version asks. */
public abstract class SQLiteOpenHelper implements AutoCloseable {
    private static final String TAG = "SQLiteOpenHelper";

    private final Context mContext;
    private final String mName;
    private final int mNewVersion;
    private SQLiteDatabase.OpenParams.Builder mParams;
    private SQLiteDatabase mDatabase;
    private boolean mIsInitializing;

    public SQLiteOpenHelper(Context context, String name, SQLiteDatabase.CursorFactory factory, int version) {
        this(context, name, factory, version, null);
    }

    public SQLiteOpenHelper(Context context, String name, SQLiteDatabase.CursorFactory factory, int version, DatabaseErrorHandler errorHandler) {
        this(context, name, version, new SQLiteDatabase.OpenParams.Builder().setCursorFactory(factory).setErrorHandler(errorHandler).build());
    }

    public SQLiteOpenHelper(Context context, String name, int version, SQLiteDatabase.OpenParams openParams) {
        if (version < 1) throw new IllegalArgumentException("Version must be >= 1, was " + version);
        mContext = context;
        mName = name;
        mNewVersion = version;
        setParams(openParams);
    }

    private void setParams(SQLiteDatabase.OpenParams openParams) {
        mParams = new SQLiteDatabase.OpenParams.Builder(openParams).addOpenFlags(SQLiteDatabase.CREATE_IF_NECESSARY);
    }

    public String getDatabaseName() {
        return mName;
    }

    public void setWriteAheadLoggingEnabled(boolean enabled) {
        synchronized (this) {
            if (mDatabase != null && mDatabase.isOpen() && !mDatabase.isReadOnly()) {
                if (enabled) {
                    mDatabase.enableWriteAheadLogging();
                } else {
                    mDatabase.disableWriteAheadLogging();
                }
            }
            if (enabled) {
                mParams.addOpenFlags(SQLiteDatabase.ENABLE_WRITE_AHEAD_LOGGING);
            } else {
                mParams.removeOpenFlags(SQLiteDatabase.ENABLE_WRITE_AHEAD_LOGGING);
            }
        }
    }

    public void setLookasideConfig(int slotSize, int slotCount) {
        synchronized (this) {
            requireClosed();
            mParams.setLookasideConfig(slotSize, slotCount);
        }
    }

    public void setOpenParams(SQLiteDatabase.OpenParams openParams) {
        if (openParams == null) throw new NullPointerException("openParams");
        synchronized (this) {
            requireClosed();
            setParams(openParams);
        }
    }

    @Deprecated
    public void setIdleConnectionTimeout(long idleConnectionTimeoutMs) {
        synchronized (this) {
            requireClosed();
            mParams.setIdleConnectionTimeout(idleConnectionTimeoutMs);
        }
    }

    private void requireClosed() {
        if (mDatabase != null && mDatabase.isOpen()) {
            throw new IllegalStateException("this cannot be set after the database has been opened");
        }
    }

    public SQLiteDatabase getWritableDatabase() {
        synchronized (this) {
            return getDatabase(true);
        }
    }

    public SQLiteDatabase getReadableDatabase() {
        synchronized (this) {
            return getDatabase(false);
        }
    }

    private SQLiteDatabase getDatabase(boolean writable) {
        if (mDatabase != null) {
            if (!mDatabase.isOpen()) {
                mDatabase = null;
            } else if (!writable || !mDatabase.isReadOnly()) {
                return mDatabase;
            }
        }
        if (mIsInitializing) throw new IllegalStateException("getDatabase called recursively");

        SQLiteDatabase db = null;
        try {
            mIsInitializing = true;
            if (mName == null) {
                db = SQLiteDatabase.createInMemory(mParams.build());
            } else {
                final File file = mContext.getDatabasePath(mName);
                final File dir = file.getParentFile();
                if (dir != null) dir.mkdirs();
                try {
                    db = SQLiteDatabase.openDatabase(file, mParams.build());
                } catch (SQLiteException e) {
                    if (writable) throw e;
                    Log.e(TAG, "Couldn't open database for writing (will try read-only):", e);
                    db = SQLiteDatabase.openDatabase(file, new SQLiteDatabase.OpenParams.Builder(mParams.build())
                            .addOpenFlags(SQLiteDatabase.OPEN_READONLY).build());
                }
            }
            onConfigure(db);
            final int version = db.getVersion();
            if (version != mNewVersion) {
                if (db.isReadOnly()) {
                    throw new SQLiteException("Can't upgrade read-only database from version " + version + " to " + mNewVersion + ": " + mName);
                }
                db.beginTransaction();
                try {
                    if (version == 0) {
                        onCreate(db);
                    } else if (version > mNewVersion) {
                        onDowngrade(db, version, mNewVersion);
                    } else {
                        onUpgrade(db, version, mNewVersion);
                    }
                    db.setVersion(mNewVersion);
                    db.setTransactionSuccessful();
                } finally {
                    db.endTransaction();
                }
            }
            onOpen(db);
            if (mDatabase != null && mDatabase != db) mDatabase.close();
            mDatabase = db;
            return db;
        } finally {
            mIsInitializing = false;
            if (db != null && db != mDatabase) db.close();
        }
    }

    @Override
    public synchronized void close() {
        if (mIsInitializing) throw new IllegalStateException("Closed during initialization");
        if (mDatabase != null && mDatabase.isOpen()) {
            mDatabase.close();
            mDatabase = null;
        }
    }

    public void onConfigure(SQLiteDatabase db) {}

    public abstract void onCreate(SQLiteDatabase db);

    public abstract void onUpgrade(SQLiteDatabase db, int oldVersion, int newVersion);

    public void onDowngrade(SQLiteDatabase db, int oldVersion, int newVersion) {
        throw new SQLiteException("Can't downgrade database from version " + oldVersion + " to " + newVersion);
    }

    public void onOpen(SQLiteDatabase db) {}
}
