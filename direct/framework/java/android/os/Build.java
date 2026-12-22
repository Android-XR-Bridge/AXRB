package android.os;

/**
 * Build information. The device is the host's choice (axrb.build.*, from its
 * device profile: direct/src/hle/device_profile.h).
 */
public class Build {
    public static final String UNKNOWN = "unknown";
    public static final String MANUFACTURER = prop("manufacturer", UNKNOWN);
    public static final String BRAND = prop("brand", UNKNOWN);
    public static final String MODEL = prop("model", UNKNOWN);
    public static final String DEVICE = prop("device", UNKNOWN);
    public static final String PRODUCT = prop("product", UNKNOWN);
    public static final String BOARD = prop("board", UNKNOWN);
    public static final String HARDWARE = prop("hardware", UNKNOWN);
    public static final String ODM_SKU = UNKNOWN;
    public static final String SKU = UNKNOWN;
    public static final String SOC_MANUFACTURER = prop("soc_manufacturer", UNKNOWN);
    public static final String SOC_MODEL = prop("soc_model", UNKNOWN);
    public static final String DISPLAY = prop("display", UNKNOWN);
    public static final String ID = prop("id", UNKNOWN);
    public static final String TAGS = "release-keys";
    public static final String TYPE = "user";
    public static final String FINGERPRINT = prop("fingerprint", UNKNOWN);
    public static final String BOOTLOADER = UNKNOWN;
    public static final String HOST = UNKNOWN;
    public static final String USER = UNKNOWN;
    public static final long TIME = 0;
    public static final String[] SUPPORTED_ABIS = {"arm64-v8a"};
    public static final String[] SUPPORTED_64_BIT_ABIS = {"arm64-v8a"};
    public static final String[] SUPPORTED_32_BIT_ABIS = {};
    @Deprecated
    public static final String CPU_ABI = "arm64-v8a";
    @Deprecated
    public static final String CPU_ABI2 = "";
    @Deprecated
    public static final String SERIAL = UNKNOWN;

    private static String prop(String name, String fallback) {
        return System.getProperty("axrb.build." + name, fallback);
    }

    public static String getSerial() {
        throw new SecurityException("getSerial: no device serial is exposed by this runtime");
    }

    public static class VERSION {
        public static final int SDK_INT = 32;
        public static final String RELEASE = "12";
        public static final String RELEASE_OR_CODENAME = "12";
        public static final String RELEASE_OR_PREVIEW_DISPLAY = "12";
        public static final int MEDIA_PERFORMANCE_CLASS = 0;
        public static final String CODENAME = "REL";
        public static final String INCREMENTAL = "0";
        public static final int PREVIEW_SDK_INT = 0;
        public static final String SECURITY_PATCH = "2024-01-01";
        public static final String BASE_OS = "";
        @Deprecated
        public static final String SDK = "32";
    }

    public static class VERSION_CODES {
        public static final int CUR_DEVELOPMENT = 10000;
        public static final int BASE = 1;
        public static final int LOLLIPOP = 21;
        public static final int LOLLIPOP_MR1 = 22;
        public static final int M = 23;
        public static final int N = 24;
        public static final int N_MR1 = 25;
        public static final int O = 26;
        public static final int O_MR1 = 27;
        public static final int P = 28;
        public static final int Q = 29;
        public static final int R = 30;
        public static final int S = 31;
        public static final int S_V2 = 32;
        public static final int TIRAMISU = 33;
        public static final int UPSIDE_DOWN_CAKE = 34;
    }

    public static class Partition {
        public static final String PARTITION_NAME_SYSTEM = "system";

        public String getName() {
            return PARTITION_NAME_SYSTEM;
        }

        public String getFingerprint() {
            return FINGERPRINT;
        }

        public long getBuildTimeMillis() {
            return TIME;
        }
    }

    public static java.util.List<Partition> getFingerprintedPartitions() {
        return java.util.Collections.singletonList(new Partition());
    }

    public static String getRadioVersion() {
        return null;
    }
}
