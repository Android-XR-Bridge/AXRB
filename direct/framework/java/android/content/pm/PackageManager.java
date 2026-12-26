package android.content.pm;

import android.content.ComponentName;
import android.content.Intent;
import android.content.IntentFilter;
import android.content.res.Resources;
import android.graphics.drawable.Drawable;
import android.os.Parcel;
import android.os.Parcelable;
import java.util.List;
import java.util.Objects;

/**
 * Package information. In the runner an application sees exactly its own
 * package (as with Android 11 package visibility and no queries); signing
 * information is never reported because signatures are not verified.
 */
public abstract class PackageManager {
    public static class NameNotFoundException extends android.util.AndroidException {
        public NameNotFoundException() {}

        public NameNotFoundException(String name) {
            super(name);
        }
    }

    /** A &lt;property&gt; of the manifest. */
    public static final class Property implements Parcelable {
        private final String mName;
        private final String mPackageName;
        private final String mClassName;
        /** Boolean, Float, Integer or String. */
        private final Object mValue;
        private final boolean mResource;

        private Property(String name, String packageName, String className, Object value, boolean resource) {
            mName = Objects.requireNonNull(name);
            mPackageName = Objects.requireNonNull(packageName);
            mClassName = className;
            mValue = value;
            mResource = resource;
        }

        /** Not public API, like the other constructors. */
        public Property(String name, boolean value, String packageName, String className) {
            this(name, packageName, className, value, false);
        }

        public Property(String name, float value, String packageName, String className) {
            this(name, packageName, className, value, false);
        }

        public Property(String name, int value, boolean isResource, String packageName, String className) {
            this(name, packageName, className, value, isResource);
        }

        public Property(String name, String value, String packageName, String className) {
            this(name, packageName, className, value, false);
        }

        public String getName() {
            return mName;
        }

        public String getPackageName() {
            return mPackageName;
        }

        /** The component it is a property of, or null for one of the application. */
        public String getClassName() {
            return mClassName;
        }

        public boolean isBoolean() {
            return mValue instanceof Boolean;
        }

        public boolean getBoolean() {
            return isBoolean() && (Boolean) mValue;
        }

        public boolean isFloat() {
            return mValue instanceof Float;
        }

        public float getFloat() {
            return isFloat() ? (Float) mValue : 0;
        }

        public boolean isInteger() {
            return mValue instanceof Integer && !mResource;
        }

        public int getInteger() {
            return isInteger() ? (Integer) mValue : 0;
        }

        public boolean isResourceId() {
            return mResource;
        }

        public int getResourceId() {
            return mResource ? (Integer) mValue : 0;
        }

        public boolean isString() {
            return mValue instanceof String;
        }

        public String getString() {
            return isString() ? (String) mValue : null;
        }

        @Override
        public int describeContents() {
            return 0;
        }

        @Override
        public void writeToParcel(Parcel dest, int flags) {
            dest.writeString(mName);
            dest.writeString(mPackageName);
            dest.writeString(mClassName);
            dest.writeValue(mValue);
            dest.writeInt(mResource ? 1 : 0);
        }

        public static final Parcelable.Creator<Property> CREATOR = new Parcelable.Creator<Property>() {
            @Override
            public Property createFromParcel(Parcel source) {
                return new Property(source.readString(), source.readString(), source.readString(),
                        source.readValue(Property.class.getClassLoader()), source.readInt() != 0);
            }

            @Override
            public Property[] newArray(int size) {
                return new Property[size];
            }
        };
    }

    public static final int GET_ACTIVITIES = 0x00000001;
    public static final int GET_RECEIVERS = 0x00000002;
    public static final int GET_SERVICES = 0x00000004;
    public static final int GET_PROVIDERS = 0x00000008;
    public static final int GET_INSTRUMENTATION = 0x00000010;
    public static final int GET_INTENT_FILTERS = 0x00000020;
    public static final int GET_SIGNATURES = 0x00000040;
    public static final int GET_RESOLVED_FILTER = 0x00000040;
    public static final int GET_META_DATA = 0x00000080;
    public static final int GET_GIDS = 0x00000100;
    public static final int GET_DISABLED_COMPONENTS = 0x00000200;
    public static final int MATCH_DISABLED_COMPONENTS = 0x00000200;
    public static final int GET_SHARED_LIBRARY_FILES = 0x00000400;
    public static final int GET_URI_PERMISSION_PATTERNS = 0x00000800;
    public static final int GET_PERMISSIONS = 0x00001000;
    public static final int GET_UNINSTALLED_PACKAGES = 0x00002000;
    public static final int MATCH_UNINSTALLED_PACKAGES = 0x00002000;
    public static final int GET_CONFIGURATIONS = 0x00004000;
    public static final int MATCH_DISABLED_UNTIL_USED_COMPONENTS = 0x00008000;
    public static final int MATCH_DEFAULT_ONLY = 0x00010000;
    public static final int MATCH_ALL = 0x00020000;
    public static final int MATCH_DIRECT_BOOT_UNAWARE = 0x00040000;
    public static final int MATCH_DIRECT_BOOT_AWARE = 0x00080000;
    public static final int MATCH_SYSTEM_ONLY = 0x00100000;
    public static final int GET_SIGNING_CERTIFICATES = 0x08000000;

    public static final int PERMISSION_GRANTED = 0;
    public static final int PERMISSION_DENIED = -1;
    public static final int SIGNATURE_MATCH = 0;
    public static final int SIGNATURE_NEITHER_SIGNED = 1;
    public static final int SIGNATURE_FIRST_NOT_SIGNED = -1;
    public static final int SIGNATURE_SECOND_NOT_SIGNED = -2;
    public static final int SIGNATURE_NO_MATCH = -3;
    public static final int SIGNATURE_UNKNOWN_PACKAGE = -4;

    public static final int COMPONENT_ENABLED_STATE_DEFAULT = 0;
    public static final int COMPONENT_ENABLED_STATE_ENABLED = 1;
    public static final int COMPONENT_ENABLED_STATE_DISABLED = 2;
    public static final int COMPONENT_ENABLED_STATE_DISABLED_USER = 3;
    public static final int COMPONENT_ENABLED_STATE_DISABLED_UNTIL_USED = 4;
    public static final int DONT_KILL_APP = 0x00000001;

    public static final int VERIFICATION_ALLOW = 1;
    public static final int VERIFICATION_REJECT = -1;

    public static final String FEATURE_TOUCHSCREEN = "android.hardware.touchscreen";
    public static final String FEATURE_TOUCHSCREEN_MULTITOUCH = "android.hardware.touchscreen.multitouch";
    public static final String FEATURE_FAKETOUCH = "android.hardware.faketouch";
    public static final String FEATURE_SCREEN_PORTRAIT = "android.hardware.screen.portrait";
    public static final String FEATURE_SCREEN_LANDSCAPE = "android.hardware.screen.landscape";
    public static final String FEATURE_CAMERA = "android.hardware.camera";
    public static final String FEATURE_CAMERA_ANY = "android.hardware.camera.any";
    public static final String FEATURE_CAMERA_FRONT = "android.hardware.camera.front";
    public static final String FEATURE_CAMERA_FLASH = "android.hardware.camera.flash";
    public static final String FEATURE_CAMERA_AUTOFOCUS = "android.hardware.camera.autofocus";
    public static final String FEATURE_MICROPHONE = "android.hardware.microphone";
    public static final String FEATURE_BLUETOOTH = "android.hardware.bluetooth";
    public static final String FEATURE_BLUETOOTH_LE = "android.hardware.bluetooth_le";
    public static final String FEATURE_NFC = "android.hardware.nfc";
    public static final String FEATURE_LOCATION = "android.hardware.location";
    public static final String FEATURE_LOCATION_GPS = "android.hardware.location.gps";
    public static final String FEATURE_LOCATION_NETWORK = "android.hardware.location.network";
    public static final String FEATURE_SENSOR_ACCELEROMETER = "android.hardware.sensor.accelerometer";
    public static final String FEATURE_SENSOR_COMPASS = "android.hardware.sensor.compass";
    public static final String FEATURE_SENSOR_GYROSCOPE = "android.hardware.sensor.gyroscope";
    public static final String FEATURE_TELEPHONY = "android.hardware.telephony";
    public static final String FEATURE_WIFI = "android.hardware.wifi";
    public static final String FEATURE_USB_HOST = "android.hardware.usb.host";
    public static final String FEATURE_FINGERPRINT = "android.hardware.fingerprint";
    public static final String FEATURE_WATCH = "android.hardware.type.watch";
    public static final String FEATURE_TELEVISION = "android.hardware.type.television";
    public static final String FEATURE_LEANBACK = "android.software.leanback";
    public static final String FEATURE_AUTOMOTIVE = "android.hardware.type.automotive";
    public static final String FEATURE_PC = "android.hardware.type.pc";
    public static final String FEATURE_WEBVIEW = "android.software.webview";
    public static final String FEATURE_APP_WIDGETS = "android.software.app_widgets";
    public static final String FEATURE_LIVE_WALLPAPER = "android.software.live_wallpaper";
    public static final String FEATURE_INPUT_METHODS = "android.software.input_methods";
    public static final String FEATURE_MANAGED_USERS = "android.software.managed_users";
    public static final String FEATURE_PRINTING = "android.software.print";

    public abstract PackageInfo getPackageInfo(String packageName, int flags) throws NameNotFoundException;

    public abstract ApplicationInfo getApplicationInfo(String packageName, int flags) throws NameNotFoundException;

    public abstract ActivityInfo getActivityInfo(ComponentName component, int flags) throws NameNotFoundException;

    public abstract List<PackageInfo> getInstalledPackages(int flags);

    public abstract List<ApplicationInfo> getInstalledApplications(int flags);

    public abstract ResolveInfo resolveActivity(Intent intent, int flags);

    public abstract List<ResolveInfo> queryIntentActivities(Intent intent, int flags);

    public abstract List<ResolveInfo> queryBroadcastReceivers(Intent intent, int flags);

    public abstract List<ResolveInfo> queryIntentServices(Intent intent, int flags);

    public abstract ResolveInfo resolveService(Intent intent, int flags);

    public abstract ServiceInfo getServiceInfo(ComponentName component, int flags) throws NameNotFoundException;

    public abstract ActivityInfo getReceiverInfo(ComponentName component, int flags) throws NameNotFoundException;

    public abstract ProviderInfo getProviderInfo(ComponentName component, int flags) throws NameNotFoundException;

    public abstract ProviderInfo resolveContentProvider(String authority, int flags);

    /** A &lt;property&gt; of the application itself. */
    public Property getProperty(String name, String packageName) throws NameNotFoundException {
        throw new UnsupportedOperationException("getProperty not implemented in subclass");
    }

    /** A &lt;property&gt; of one of its components. */
    public Property getProperty(String name, ComponentName component) throws NameNotFoundException {
        throw new UnsupportedOperationException("getProperty not implemented in subclass");
    }

    public abstract Intent getLaunchIntentForPackage(String packageName);

    public abstract Intent getLeanbackLaunchIntentForPackage(String packageName);

    public abstract CharSequence getApplicationLabel(ApplicationInfo info);

    public abstract Drawable getApplicationIcon(ApplicationInfo info);

    public abstract Drawable getApplicationIcon(String packageName) throws NameNotFoundException;

    public abstract Drawable getActivityIcon(ComponentName activityName) throws NameNotFoundException;

    public abstract Drawable getDefaultActivityIcon();

    public abstract CharSequence getText(String packageName, int resid, ApplicationInfo appInfo);

    public abstract Drawable getDrawable(String packageName, int resid, ApplicationInfo appInfo);

    /** @hide */
    public abstract Drawable loadItemIcon(PackageItemInfo itemInfo, ApplicationInfo appInfo);

    public abstract Resources getResourcesForApplication(ApplicationInfo app) throws NameNotFoundException;

    public abstract Resources getResourcesForApplication(String packageName) throws NameNotFoundException;

    public abstract boolean hasSystemFeature(String featureName);

    public FeatureInfo[] getSystemAvailableFeatures() {
        return new FeatureInfo[0];
    }

    public abstract boolean hasSystemFeature(String featureName, int version);

    public abstract int checkPermission(String permName, String packageName);

    public abstract int checkSignatures(String packageName1, String packageName2);

    public static final int CERT_INPUT_RAW_X509 = 0;
    public static final int CERT_INPUT_SHA256 = 1;

    public boolean hasSigningCertificate(String packageName, byte[] certificate, int type) {
        throw new UnsupportedOperationException("hasSigningCertificate not implemented in subclass");
    }

    public boolean hasSigningCertificate(int uid, byte[] certificate, int type) {
        throw new UnsupportedOperationException("hasSigningCertificate not implemented in subclass");
    }

    public abstract String getInstallerPackageName(String packageName);

    public InstallSourceInfo getInstallSourceInfo(String packageName) throws NameNotFoundException {
        throw new UnsupportedOperationException("getInstallSourceInfo not implemented");
    }

    public abstract PackageInstaller getPackageInstaller();


    public abstract String[] getPackagesForUid(int uid);

    public abstract String getNameForUid(int uid);

    public abstract void setComponentEnabledSetting(ComponentName componentName, int newState, int flags);

    public abstract int getComponentEnabledSetting(ComponentName componentName);

    public abstract void setApplicationEnabledSetting(String packageName, int newState, int flags);

    public abstract int getApplicationEnabledSetting(String packageName);

    public abstract boolean isSafeMode();

    public abstract boolean isInstantApp();

    public abstract int getPackageUid(String packageName, int flags) throws NameNotFoundException;

    public abstract List<IntentFilter> getIntentFilters(ComponentName component);

    /** Flags of 64 bits, for the getters since Android 13. */
    public static class Flags {
        private final long mValue;

        protected Flags(long value) {
            mValue = value;
        }

        public long getValue() {
            return mValue;
        }
    }

    public static final class PackageInfoFlags extends Flags {
        private PackageInfoFlags(long value) {
            super(value);
        }

        public static PackageInfoFlags of(long value) {
            return new PackageInfoFlags(value);
        }
    }

    public static final class ApplicationInfoFlags extends Flags {
        private ApplicationInfoFlags(long value) {
            super(value);
        }

        public static ApplicationInfoFlags of(long value) {
            return new ApplicationInfoFlags(value);
        }
    }

    public static final class ComponentInfoFlags extends Flags {
        private ComponentInfoFlags(long value) {
            super(value);
        }

        public static ComponentInfoFlags of(long value) {
            return new ComponentInfoFlags(value);
        }
    }

    public static final class ResolveInfoFlags extends Flags {
        private ResolveInfoFlags(long value) {
            super(value);
        }

        public static ResolveInfoFlags of(long value) {
            return new ResolveInfoFlags(value);
        }
    }

    // The getters of Android 13 and later: the older ones with the flags in an object. This package manager knows
    // no flag above the 32 bits of the older ones.

    public PackageInfo getPackageInfo(String packageName, PackageInfoFlags flags) throws NameNotFoundException {
        return getPackageInfo(packageName, (int) flags.getValue());
    }

    public int getPackageUid(String packageName, PackageInfoFlags flags) throws NameNotFoundException {
        return getPackageUid(packageName, (int) flags.getValue());
    }

    public ApplicationInfo getApplicationInfo(String packageName, ApplicationInfoFlags flags)
            throws NameNotFoundException {
        return getApplicationInfo(packageName, (int) flags.getValue());
    }

    public ActivityInfo getActivityInfo(ComponentName component, ComponentInfoFlags flags)
            throws NameNotFoundException {
        return getActivityInfo(component, (int) flags.getValue());
    }

    public ActivityInfo getReceiverInfo(ComponentName component, ComponentInfoFlags flags)
            throws NameNotFoundException {
        return getReceiverInfo(component, (int) flags.getValue());
    }

    public ServiceInfo getServiceInfo(ComponentName component, ComponentInfoFlags flags)
            throws NameNotFoundException {
        return getServiceInfo(component, (int) flags.getValue());
    }

    public ProviderInfo getProviderInfo(ComponentName component, ComponentInfoFlags flags)
            throws NameNotFoundException {
        return getProviderInfo(component, (int) flags.getValue());
    }

    public ProviderInfo resolveContentProvider(String authority, ComponentInfoFlags flags) {
        return resolveContentProvider(authority, (int) flags.getValue());
    }

    public List<PackageInfo> getInstalledPackages(PackageInfoFlags flags) {
        return getInstalledPackages((int) flags.getValue());
    }

    public List<ApplicationInfo> getInstalledApplications(ApplicationInfoFlags flags) {
        return getInstalledApplications((int) flags.getValue());
    }

    public ResolveInfo resolveActivity(Intent intent, ResolveInfoFlags flags) {
        return resolveActivity(intent, (int) flags.getValue());
    }

    public ResolveInfo resolveService(Intent intent, ResolveInfoFlags flags) {
        return resolveService(intent, (int) flags.getValue());
    }

    public List<ResolveInfo> queryIntentActivities(Intent intent, ResolveInfoFlags flags) {
        return queryIntentActivities(intent, (int) flags.getValue());
    }

    public List<ResolveInfo> queryIntentServices(Intent intent, ResolveInfoFlags flags) {
        return queryIntentServices(intent, (int) flags.getValue());
    }

    public List<ResolveInfo> queryBroadcastReceivers(Intent intent, ResolveInfoFlags flags) {
        return queryBroadcastReceivers(intent, (int) flags.getValue());
    }
}
