package android.database;

/** A cursor was used that is deactivated or closed. */
public class StaleDataException extends RuntimeException {
    public StaleDataException() {}

    public StaleDataException(String description) {
        super(description);
    }
}
