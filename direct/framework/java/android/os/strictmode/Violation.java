package android.os.strictmode;

/** Base of the StrictMode violation types (never raised by this runtime). */
public abstract class Violation extends Throwable {
    Violation(String message) {
        super(message);
    }
}
