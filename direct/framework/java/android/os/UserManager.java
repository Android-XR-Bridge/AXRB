package android.os;

import android.content.Context;
import java.util.Collections;
import java.util.List;

/** A single, unrestricted, unlocked primary user. */
public class UserManager {
    public static final String DISALLOW_MODIFY_ACCOUNTS = "no_modify_accounts";
    public static final String DISALLOW_CONFIG_WIFI = "no_config_wifi";
    public static final String DISALLOW_INSTALL_APPS = "no_install_apps";
    public static final String DISALLOW_UNINSTALL_APPS = "no_uninstall_apps";
    public static final String DISALLOW_SHARE_LOCATION = "no_share_location";
    public static final String DISALLOW_INSTALL_UNKNOWN_SOURCES = "no_install_unknown_sources";
    public static final String DISALLOW_CONFIG_BLUETOOTH = "no_config_bluetooth";
    public static final String DISALLOW_BLUETOOTH = "no_bluetooth";
    public static final String DISALLOW_USB_FILE_TRANSFER = "no_usb_file_transfer";
    public static final String DISALLOW_CONFIG_CREDENTIALS = "no_config_credentials";
    public static final String DISALLOW_REMOVE_USER = "no_remove_user";
    public static final String DISALLOW_DEBUGGING_FEATURES = "no_debugging_features";
    public static final String DISALLOW_CONFIG_LOCATION = "no_config_location";
    public static final String DISALLOW_ADJUST_VOLUME = "no_adjust_volume";
    public static final String DISALLOW_OUTGOING_CALLS = "no_outgoing_calls";
    public static final String DISALLOW_SMS = "no_sms";
    public static final String DISALLOW_FUN = "no_fun";
    public static final String DISALLOW_CREATE_WINDOWS = "no_create_windows";
    public static final String DISALLOW_CROSS_PROFILE_COPY_PASTE = "no_cross_profile_copy_paste";
    public static final String DISALLOW_OUTGOING_BEAM = "no_outgoing_beam";
    public static final String DISALLOW_ADD_USER = "no_add_user";
    public static final String DISALLOW_NETWORK_RESET = "no_network_reset";
    public static final String DISALLOW_FACTORY_RESET = "no_factory_reset";
    public static final String DISALLOW_SAFE_BOOT = "no_safe_boot";
    public static final String DISALLOW_MOUNT_PHYSICAL_MEDIA = "no_physical_media";
    public static final String DISALLOW_UNMUTE_MICROPHONE = "no_unmute_microphone";
    public static final String DISALLOW_SET_WALLPAPER = "no_set_wallpaper";
    public static final String DISALLOW_CAMERA_TOGGLE = "disallow_camera_toggle";
    public static final String DISALLOW_MICROPHONE_TOGGLE = "disallow_microphone_toggle";
    public static final String ALLOW_PARENT_PROFILE_APP_LINKING = "allow_parent_profile_app_linking";
    public static final String KEY_RESTRICTIONS_PENDING = "restrictions_pending";

    public static final int USER_OPERATION_SUCCESS = 0;
    public static final int USER_OPERATION_ERROR_UNKNOWN = 1;
    public static final int USER_CREATION_FAILED_NOT_PERMITTED = 1;
    public static final int USER_CREATION_FAILED_NO_MORE_USERS = 2;

    private final Context mContext;
    private final long mCreationTime = System.currentTimeMillis();

    public UserManager(Context context) {
        mContext = context;
    }

    public static boolean supportsMultipleUsers() {
        return false;
    }

    public boolean isUserAGoat() {
        return false;
    }

    public boolean isSystemUser() {
        return true;
    }

    public boolean isDemoUser() {
        return false;
    }

    public boolean isManagedProfile() {
        return false;
    }

    public boolean isProfile() {
        return false;
    }

    public boolean isUserForeground() {
        return true;
    }

    public boolean isUserRunning(UserHandle user) {
        return isOwner(user);
    }

    public boolean isUserRunningOrStopping(UserHandle user) {
        return isOwner(user);
    }

    public boolean isUserUnlocked() {
        return true;
    }

    public boolean isUserUnlocked(UserHandle user) {
        return isOwner(user);
    }

    public boolean isQuietModeEnabled(UserHandle userHandle) {
        return false;
    }

    public String getUserName() {
        return "Owner";
    }

    public int getUserCount() {
        return 1;
    }

    public List<UserHandle> getUserProfiles() {
        return Collections.singletonList(Process.myUserHandle());
    }

    public long getSerialNumberForUser(UserHandle user) {
        return isOwner(user) ? 0 : -1;
    }

    public UserHandle getUserForSerialNumber(long serialNumber) {
        return serialNumber == 0 ? Process.myUserHandle() : null;
    }

    public long getUserCreationTime(UserHandle userHandle) {
        if (!isOwner(userHandle)) throw new SecurityException("not a profile of the calling user");
        return mCreationTime;
    }

    public Bundle getUserRestrictions() {
        return new Bundle();
    }

    public Bundle getUserRestrictions(UserHandle userHandle) {
        return new Bundle();
    }

    public boolean hasUserRestriction(String restrictionKey) {
        return false;
    }

    public Bundle getApplicationRestrictions(String packageName) {
        return new Bundle();
    }

    public boolean requestQuietModeEnabled(boolean enableQuietMode, UserHandle userHandle) {
        return false;
    }

    private static boolean isOwner(UserHandle user) {
        return user != null && user.getIdentifier() == Process.myUserHandle().getIdentifier();
    }
}
