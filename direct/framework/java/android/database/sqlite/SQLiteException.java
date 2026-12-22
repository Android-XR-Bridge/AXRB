package android.database.sqlite;

import android.database.SQLException;

/** An error of the database library. */
public class SQLiteException extends SQLException {
    public SQLiteException() {}

    public SQLiteException(String error) {
        super(error);
    }

    public SQLiteException(String error, Throwable cause) {
        super(error, cause);
    }
}
