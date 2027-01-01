package android.media;

import java.util.UUID;

/** Protected content needs a device's keys: no scheme is supported. */
public final class MediaDrm implements AutoCloseable {
    public MediaDrm(UUID uuid) throws UnsupportedSchemeException {
        if (uuid == null) throw new IllegalArgumentException("uuid must not be null");
        throw new UnsupportedSchemeException("no DRM scheme " + uuid);
    }

    public static boolean isCryptoSchemeSupported(UUID uuid) {
        return false;
    }

    public static boolean isCryptoSchemeSupported(UUID uuid, String mimeType) {
        return false;
    }

    public static boolean isCryptoSchemeSupported(UUID uuid, String mimeType, int securityLevel) {
        return false;
    }

    @Override
    public void close() {}
}
