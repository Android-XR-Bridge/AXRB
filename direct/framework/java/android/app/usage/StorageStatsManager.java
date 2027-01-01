package android.app.usage;

import java.io.File;
import java.io.IOException;
import java.util.UUID;

public class StorageStatsManager {
    /** @hide */
    public StorageStatsManager() {}

    public long getTotalBytes(UUID storageUuid) throws IOException {
        return new File("/data").getTotalSpace();
    }

    public long getFreeBytes(UUID storageUuid) throws IOException {
        return new File("/data").getUsableSpace();
    }
}
