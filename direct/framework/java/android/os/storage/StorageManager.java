package android.os.storage;

import java.io.File;
import java.io.FileDescriptor;
import java.io.IOException;
import java.util.UUID;

/** One volume, with the space the host's disk has. */
public class StorageManager {
    public static final UUID UUID_DEFAULT = UUID.fromString("41217664-9172-527a-b3d5-edabb50a7d69");

    /** @hide */
    public StorageManager() {}

    public UUID getUuidForPath(File path) throws IOException {
        return UUID_DEFAULT;
    }

    public long getAllocatableBytes(UUID storageUuid) throws IOException {
        return new File("/data").getUsableSpace();
    }

    public void allocateBytes(UUID storageUuid, long bytes) throws IOException {
        if (bytes > getAllocatableBytes(storageUuid)) throw new IOException("not enough space for " + bytes + " bytes");
    }

    public void allocateBytes(FileDescriptor fd, long bytes) throws IOException {
        allocateBytes(UUID_DEFAULT, bytes);
    }

    public long getCacheQuotaBytes(UUID storageUuid) throws IOException {
        return 1L << 30;
    }

    public long getCacheSizeBytes(UUID storageUuid) throws IOException {
        return 0;
    }
}
