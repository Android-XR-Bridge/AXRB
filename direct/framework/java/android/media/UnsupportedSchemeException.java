package android.media;

/** No plugin for a DRM scheme. */
public final class UnsupportedSchemeException extends MediaDrmException {
    public UnsupportedSchemeException(String detailMessage) {
        super(detailMessage);
    }
}
