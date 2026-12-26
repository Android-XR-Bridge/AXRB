package android.content.pm;

import java.io.IOException;

/** Installs apps: none here. No installation is ever under way, and none can be started. */
public class PackageInstaller {
    /** @hide */
    public PackageInstaller() {}

    public static class SessionParams {
        public static final int MODE_FULL_INSTALL = 1;
        public static final int MODE_INHERIT_EXISTING = 2;

        public SessionParams(int mode) {}
    }

    public int createSession(SessionParams params) throws IOException {
        throw new IOException("This device installs no apps");
    }
}
