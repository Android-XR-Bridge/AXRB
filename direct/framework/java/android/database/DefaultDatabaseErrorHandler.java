package android.database;

import android.database.sqlite.SQLiteDatabase;
import android.util.Log;
import java.io.File;

/** Deletes a database that is corrupt. */
public final class DefaultDatabaseErrorHandler implements DatabaseErrorHandler {
    public DefaultDatabaseErrorHandler() {}

    @Override
    public void onCorruption(SQLiteDatabase db) {
        final String path = db.getPath();
        Log.e("DefaultDatabaseErrorHandler", "Corruption reported by sqlite on database: " + path);
        if (db.isOpen()) db.close();
        if (!path.equals(":memory:")) SQLiteDatabase.deleteDatabase(new File(path));
    }
}
