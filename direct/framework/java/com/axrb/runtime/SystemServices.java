package com.axrb.runtime;

/** The managers of Android's system services that ContextImpl does not make itself, by the service's name. */
public final class SystemServices {
    private static final String[][] SERVICES = {
            {"uimode", "android.app.UiModeManager"},
            {"storage", "android.os.storage.StorageManager"},
            {"storagestats", "android.app.usage.StorageStatsManager"},
            {"keyguard", "android.app.KeyguardManager"},
            {"media_router", "android.media.MediaRouter"},
            {"media_session", "android.media.session.MediaSessionManager"},
            {"download", "android.app.DownloadManager"},
            {"usb", "android.hardware.usb.UsbManager"},
            {"nfc", "android.nfc.NfcManager"},
            {"wifip2p", "android.net.wifi.p2p.WifiP2pManager"},
            {"servicediscovery", "android.net.nsd.NsdManager"},
            {"captioning", "android.view.accessibility.CaptioningManager"},
            {"usagestats", "android.app.usage.UsageStatsManager"},
            {"textservices", "android.view.textservice.TextServicesManager"},
            {"search", "android.app.SearchManager"},
            {"device_policy", "android.app.admin.DevicePolicyManager"},
            {"appwidget", "android.appwidget.AppWidgetManager"},
            {"biometric", "android.hardware.biometrics.BiometricManager"},
            {"carrier_config", "android.telephony.CarrierConfigManager"},
            {"companiondevice", "android.companion.CompanionDeviceManager"},
            {"consumer_ir", "android.hardware.ConsumerIrManager"},
            {"crossprofileapps", "android.content.pm.CrossProfileApps"},
            {"dropbox", "android.os.DropBoxManager"},
            {"fingerprint", "android.hardware.fingerprint.FingerprintManager"},
            {"game", "android.app.GameManager"},
            {"hardware_properties", "android.os.HardwarePropertiesManager"},
            {"launcherapps", "android.content.pm.LauncherApps"},
            {"locale", "android.app.LocaleManager"},
            {"media_metrics", "android.media.metrics.MediaMetricsManager"},
            {"media_projection", "android.media.projection.MediaProjectionManager"},
            {"midi", "android.media.midi.MidiManager"},
            {"netstats", "android.app.usage.NetworkStatsManager"},
            {"performance_hint", "android.os.PerformanceHintManager"},
            {"print", "android.print.PrintManager"},
            {"restrictions", "android.content.RestrictionsManager"},
            {"role", "android.app.role.RoleManager"},
            {"shortcut", "android.content.pm.ShortcutManager"},
            {"statusbar", "android.app.StatusBarManager"},
            {"systemhealth", "android.os.health.SystemHealthManager"},
            {"telecom", "android.telecom.TelecomManager"},
            {"telephony_subscription_service", "android.telephony.SubscriptionManager"},
            {"textclassification", "android.view.textclassifier.TextClassificationManager"},
            {"tv_input", "android.media.tv.TvInputManager"},
            {"wallpaper", "android.app.WallpaperManager"},
    };

    private SystemServices() {}

    public static String classOf(String service) {
        for (String[] s : SERVICES) if (s[0].equals(service)) return s[1];
        return null;
    }

    public static String nameOf(String className) {
        for (String[] s : SERVICES) if (s[1].equals(className)) return s[0];
        return null;
    }
}
