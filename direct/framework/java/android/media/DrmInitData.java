package android.media;

import java.util.UUID;

/** Encrypted media's setup data; there is none here. */
public abstract class DrmInitData {
    DrmInitData() {}

    public abstract SchemeInitData get(UUID schemeUuid);

    public static final class SchemeInitData {
        public static final UUID UUID_NIL = new UUID(0, 0);
        public final UUID uuid;
        public final String mimeType;
        public final byte[] data;

        public SchemeInitData(UUID uuid, String mimeType, byte[] data) {
            this.uuid = uuid;
            this.mimeType = mimeType;
            this.data = data;
        }
    }
}
