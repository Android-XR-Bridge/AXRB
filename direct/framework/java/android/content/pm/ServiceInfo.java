package android.content.pm;

public class ServiceInfo extends ComponentInfo {
    public static final int FLAG_STOP_WITH_TASK = 0x0001;
    public static final int FLAG_ISOLATED_PROCESS = 0x0002;
    public static final int FLAG_EXTERNAL_SERVICE = 0x0004;
    public static final int FLAG_USE_APP_ZYGOTE = 0x0008;
    public static final int FLAG_SINGLE_USER = 0x40000000;

    public static final int FOREGROUND_SERVICE_TYPE_MANIFEST = -1;
    public static final int FOREGROUND_SERVICE_TYPE_NONE = 0;
    public static final int FOREGROUND_SERVICE_TYPE_DATA_SYNC = 1 << 0;
    public static final int FOREGROUND_SERVICE_TYPE_MEDIA_PLAYBACK = 1 << 1;
    public static final int FOREGROUND_SERVICE_TYPE_PHONE_CALL = 1 << 2;
    public static final int FOREGROUND_SERVICE_TYPE_LOCATION = 1 << 3;
    public static final int FOREGROUND_SERVICE_TYPE_CONNECTED_DEVICE = 1 << 4;
    public static final int FOREGROUND_SERVICE_TYPE_MEDIA_PROJECTION = 1 << 5;
    public static final int FOREGROUND_SERVICE_TYPE_CAMERA = 1 << 6;
    public static final int FOREGROUND_SERVICE_TYPE_MICROPHONE = 1 << 7;

    public String permission;
    public int flags;

    private int mForegroundServiceType = FOREGROUND_SERVICE_TYPE_NONE;

    public ServiceInfo() {}

    public ServiceInfo(ServiceInfo orig) {
        super(orig);
        permission = orig.permission;
        flags = orig.flags;
        mForegroundServiceType = orig.mForegroundServiceType;
    }

    public int getForegroundServiceType() {
        return mForegroundServiceType;
    }

    @Override
    public String toString() {
        return "ServiceInfo{" + Integer.toHexString(System.identityHashCode(this)) + " " + name + "}";
    }
}
