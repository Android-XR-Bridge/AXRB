package android.app;

import android.content.Context;
import android.content.pm.PackageManager;
import android.os.Process;
import java.util.HashMap;

/**
 * App ops of this app only. An op backed by a runtime permission is allowed
 * exactly when the permission is granted; other ops report MODE_DEFAULT
 * (the platform default for this app, i.e. no special access).
 */
public class AppOpsManager {
    public static final int MODE_ALLOWED = 0;
    public static final int MODE_IGNORED = 1;
    public static final int MODE_ERRORED = 2;
    public static final int MODE_DEFAULT = 3;
    public static final int MODE_FOREGROUND = 4;

    public static final int WATCH_FOREGROUND_CHANGES = 1;

    public static final String OPSTR_COARSE_LOCATION = "android:coarse_location";
    public static final String OPSTR_FINE_LOCATION = "android:fine_location";
    public static final String OPSTR_MONITOR_LOCATION = "android:monitor_location";
    public static final String OPSTR_MONITOR_HIGH_POWER_LOCATION = "android:monitor_location_high_power";
    public static final String OPSTR_GET_USAGE_STATS = "android:get_usage_stats";
    public static final String OPSTR_ACTIVATE_VPN = "android:activate_vpn";
    public static final String OPSTR_READ_CONTACTS = "android:read_contacts";
    public static final String OPSTR_WRITE_CONTACTS = "android:write_contacts";
    public static final String OPSTR_READ_CALL_LOG = "android:read_call_log";
    public static final String OPSTR_WRITE_CALL_LOG = "android:write_call_log";
    public static final String OPSTR_READ_CALENDAR = "android:read_calendar";
    public static final String OPSTR_WRITE_CALENDAR = "android:write_calendar";
    public static final String OPSTR_CALL_PHONE = "android:call_phone";
    public static final String OPSTR_READ_SMS = "android:read_sms";
    public static final String OPSTR_RECEIVE_SMS = "android:receive_sms";
    public static final String OPSTR_SEND_SMS = "android:send_sms";
    public static final String OPSTR_CAMERA = "android:camera";
    public static final String OPSTR_RECORD_AUDIO = "android:record_audio";
    public static final String OPSTR_READ_PHONE_STATE = "android:read_phone_state";
    public static final String OPSTR_ADD_VOICEMAIL = "android:add_voicemail";
    public static final String OPSTR_USE_SIP = "android:use_sip";
    public static final String OPSTR_PROCESS_OUTGOING_CALLS = "android:process_outgoing_calls";
    public static final String OPSTR_USE_FINGERPRINT = "android:use_fingerprint";
    public static final String OPSTR_BODY_SENSORS = "android:body_sensors";
    public static final String OPSTR_READ_CELL_BROADCASTS = "android:read_cell_broadcasts";
    public static final String OPSTR_MOCK_LOCATION = "android:mock_location";
    public static final String OPSTR_READ_EXTERNAL_STORAGE = "android:read_external_storage";
    public static final String OPSTR_WRITE_EXTERNAL_STORAGE = "android:write_external_storage";
    public static final String OPSTR_SYSTEM_ALERT_WINDOW = "android:system_alert_window";
    public static final String OPSTR_WRITE_SETTINGS = "android:write_settings";
    public static final String OPSTR_GET_ACCOUNTS = "android:get_accounts";
    public static final String OPSTR_READ_PHONE_NUMBERS = "android:read_phone_numbers";
    public static final String OPSTR_PICTURE_IN_PICTURE = "android:picture_in_picture";
    public static final String OPSTR_ANSWER_PHONE_CALLS = "android:answer_phone_calls";
    public static final String OPSTR_ACCEPT_HANDOVER = "android:accept_handover";
    public static final String OPSTR_ACTIVITY_RECOGNITION = "android:activity_recognition";
    public static final String OPSTR_START_FOREGROUND = "android:start_foreground";
    public static final String OPSTR_SMS_FINANCIAL_TRANSACTIONS = "android:sms_financial_transactions";
    public static final String OPSTR_MANAGE_EXTERNAL_STORAGE = "android:manage_external_storage";
    public static final String OPSTR_INTERACT_ACROSS_PROFILES = "android:interact_across_profiles";
    public static final String OPSTR_LOADER_USAGE_STATS = "android:loader_usage_stats";
    public static final String OPSTR_NO_ISOLATED_STORAGE = "android:no_isolated_storage";

    public interface OnOpChangedListener {
        void onOpChanged(String op, String packageName);
    }

    public interface OnOpActiveChangedListener {
        void onOpActiveChanged(String op, int uid, String packageName, boolean active);
    }

    private static final HashMap<String, String> OP_PERMISSIONS = new HashMap<String, String>();

    static {
        OP_PERMISSIONS.put(OPSTR_COARSE_LOCATION, "android.permission.ACCESS_COARSE_LOCATION");
        OP_PERMISSIONS.put(OPSTR_FINE_LOCATION, "android.permission.ACCESS_FINE_LOCATION");
        OP_PERMISSIONS.put(OPSTR_READ_CONTACTS, "android.permission.READ_CONTACTS");
        OP_PERMISSIONS.put(OPSTR_WRITE_CONTACTS, "android.permission.WRITE_CONTACTS");
        OP_PERMISSIONS.put(OPSTR_READ_CALL_LOG, "android.permission.READ_CALL_LOG");
        OP_PERMISSIONS.put(OPSTR_WRITE_CALL_LOG, "android.permission.WRITE_CALL_LOG");
        OP_PERMISSIONS.put(OPSTR_READ_CALENDAR, "android.permission.READ_CALENDAR");
        OP_PERMISSIONS.put(OPSTR_WRITE_CALENDAR, "android.permission.WRITE_CALENDAR");
        OP_PERMISSIONS.put(OPSTR_CALL_PHONE, "android.permission.CALL_PHONE");
        OP_PERMISSIONS.put(OPSTR_READ_SMS, "android.permission.READ_SMS");
        OP_PERMISSIONS.put(OPSTR_RECEIVE_SMS, "android.permission.RECEIVE_SMS");
        OP_PERMISSIONS.put(OPSTR_SEND_SMS, "android.permission.SEND_SMS");
        OP_PERMISSIONS.put(OPSTR_CAMERA, "android.permission.CAMERA");
        OP_PERMISSIONS.put(OPSTR_RECORD_AUDIO, "android.permission.RECORD_AUDIO");
        OP_PERMISSIONS.put(OPSTR_READ_PHONE_STATE, "android.permission.READ_PHONE_STATE");
        OP_PERMISSIONS.put(OPSTR_ADD_VOICEMAIL, "com.android.voicemail.permission.ADD_VOICEMAIL");
        OP_PERMISSIONS.put(OPSTR_USE_SIP, "android.permission.USE_SIP");
        OP_PERMISSIONS.put(OPSTR_PROCESS_OUTGOING_CALLS, "android.permission.PROCESS_OUTGOING_CALLS");
        OP_PERMISSIONS.put(OPSTR_BODY_SENSORS, "android.permission.BODY_SENSORS");
        OP_PERMISSIONS.put(OPSTR_READ_EXTERNAL_STORAGE, "android.permission.READ_EXTERNAL_STORAGE");
        OP_PERMISSIONS.put(OPSTR_WRITE_EXTERNAL_STORAGE, "android.permission.WRITE_EXTERNAL_STORAGE");
        OP_PERMISSIONS.put(OPSTR_READ_PHONE_NUMBERS, "android.permission.READ_PHONE_NUMBERS");
        OP_PERMISSIONS.put(OPSTR_ANSWER_PHONE_CALLS, "android.permission.ANSWER_PHONE_CALLS");
        OP_PERMISSIONS.put(OPSTR_ACCEPT_HANDOVER, "android.permission.ACCEPT_HANDOVER");
        OP_PERMISSIONS.put(OPSTR_ACTIVITY_RECOGNITION, "android.permission.ACTIVITY_RECOGNITION");
        OP_PERMISSIONS.put(OPSTR_USE_FINGERPRINT, "android.permission.USE_FINGERPRINT");
        OP_PERMISSIONS.put(OPSTR_START_FOREGROUND, "android.permission.FOREGROUND_SERVICE");
    }

    private final Context mContext;

    public AppOpsManager(Context context) {
        mContext = context;
    }

    public static String permissionToOp(String permission) {
        for (java.util.Map.Entry<String, String> e : OP_PERMISSIONS.entrySet()) {
            if (e.getValue().equals(permission)) return e.getKey();
        }
        return null;
    }

    private boolean isSelf(int uid, String packageName) {
        return uid == Process.myUid() && (packageName == null || packageName.equals(mContext.getPackageName()));
    }

    private int modeFor(String op, int uid, String packageName) {
        if (op == null) throw new IllegalArgumentException("op == null");
        if (!isSelf(uid, packageName)) return MODE_ERRORED;
        String permission = OP_PERMISSIONS.get(op);
        if (permission == null) return MODE_DEFAULT;
        return mContext.checkSelfPermission(permission) == PackageManager.PERMISSION_GRANTED ? MODE_ALLOWED
                : MODE_IGNORED;
    }

    private int checked(int mode, String op, int uid, String packageName) {
        if (mode == MODE_ERRORED) {
            throw new SecurityException("Operation " + op + " not allowed for uid " + uid + " package " + packageName);
        }
        return mode;
    }

    public void checkPackage(int uid, String packageName) {
        if (!isSelf(uid, packageName) || packageName == null) {
            throw new SecurityException("Package " + packageName + " does not belong to " + uid);
        }
    }

    @Deprecated
    public int checkOp(String op, int uid, String packageName) {
        return unsafeCheckOp(op, uid, packageName);
    }

    @Deprecated
    public int checkOpNoThrow(String op, int uid, String packageName) {
        return unsafeCheckOpNoThrow(op, uid, packageName);
    }

    public int unsafeCheckOp(String op, int uid, String packageName) {
        return checked(modeFor(op, uid, packageName), op, uid, packageName);
    }

    public int unsafeCheckOpNoThrow(String op, int uid, String packageName) {
        return modeFor(op, uid, packageName);
    }

    public int unsafeCheckOpRaw(String op, int uid, String packageName) {
        return modeFor(op, uid, packageName);
    }

    public int unsafeCheckOpRawNoThrow(String op, int uid, String packageName) {
        return modeFor(op, uid, packageName);
    }

    @Deprecated
    public int noteOp(String op, int uid, String packageName) {
        return noteOp(op, uid, packageName, null, null);
    }

    public int noteOp(String op, int uid, String packageName, String attributionTag, String message) {
        return checked(modeFor(op, uid, packageName), op, uid, packageName);
    }

    @Deprecated
    public int noteOpNoThrow(String op, int uid, String packageName) {
        return noteOpNoThrow(op, uid, packageName, null, null);
    }

    public int noteOpNoThrow(String op, int uid, String packageName, String attributionTag, String message) {
        return modeFor(op, uid, packageName);
    }

    @Deprecated
    public int noteProxyOp(String op, String proxiedPackageName) {
        return checked(modeFor(op, Process.myUid(), proxiedPackageName), op, Process.myUid(), proxiedPackageName);
    }

    public int noteProxyOp(String op, String proxiedPackageName, int proxiedUid, String proxiedAttributionTag,
            String message) {
        return checked(modeFor(op, proxiedUid, proxiedPackageName), op, proxiedUid, proxiedPackageName);
    }

    @Deprecated
    public int noteProxyOpNoThrow(String op, String proxiedPackageName) {
        return modeFor(op, Process.myUid(), proxiedPackageName);
    }

    @Deprecated
    public int noteProxyOpNoThrow(String op, String proxiedPackageName, int proxiedUid) {
        return modeFor(op, proxiedUid, proxiedPackageName);
    }

    public int noteProxyOpNoThrow(String op, String proxiedPackageName, int proxiedUid,
            String proxiedAttributionTag, String message) {
        return modeFor(op, proxiedUid, proxiedPackageName);
    }

    @Deprecated
    public int startOp(String op, int uid, String packageName) {
        return startOp(op, uid, packageName, null, null);
    }

    public int startOp(String op, int uid, String packageName, String attributionTag, String message) {
        return checked(modeFor(op, uid, packageName), op, uid, packageName);
    }

    @Deprecated
    public int startOpNoThrow(String op, int uid, String packageName) {
        return startOpNoThrow(op, uid, packageName, null, null);
    }

    public int startOpNoThrow(String op, int uid, String packageName, String attributionTag, String message) {
        return modeFor(op, uid, packageName);
    }

    @Deprecated
    public void finishOp(String op, int uid, String packageName) {}

    public void finishOp(String op, int uid, String packageName, String attributionTag) {}

    public boolean isOpActive(String op, int uid, String packageName) {
        return false;
    }

    // Modes never change in this runtime, so watchers are never called.
    public void startWatchingMode(String op, String packageName, OnOpChangedListener callback) {}

    public void startWatchingMode(String op, String packageName, int flags, OnOpChangedListener callback) {}

    public void stopWatchingMode(OnOpChangedListener callback) {}

    public void startWatchingActive(String[] ops, java.util.concurrent.Executor executor,
            OnOpActiveChangedListener callback) {}

    public void stopWatchingActive(OnOpActiveChangedListener callback) {}
}
