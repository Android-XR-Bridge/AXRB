package android.util;

import java.io.IOException;

/** The text that a Base64 stream was given is not Base64. */
public class Base64DataException extends IOException {
    public Base64DataException(String detailMessage) {
        super(detailMessage);
    }
}
