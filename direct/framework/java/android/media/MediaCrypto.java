package android.media;

import java.util.UUID;

/** Content protection: no scheme is supported. */
public final class MediaCrypto {
    public MediaCrypto(UUID uuid, byte[] sessionId) throws MediaCryptoException {
        throw new MediaCryptoException("Failed to instantiate crypto object.");
    }

    public static boolean isCryptoSchemeSupported(UUID uuid) {
        return false;
    }

    public boolean requiresSecureDecoderComponent(String mime) {
        return false;
    }

    public void setMediaDrmSession(byte[] sessionId) throws MediaCryptoException {}

    public void release() {}
}
