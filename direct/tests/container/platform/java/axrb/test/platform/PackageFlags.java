package axrb.test.platform;

import static axrb.test.platform.MainActivity.fails;
import static axrb.test.platform.MainActivity.same;

import android.content.ComponentName;
import android.content.Context;
import android.content.Intent;
import android.content.pm.PackageInfo;
import android.content.pm.PackageManager;
import android.content.pm.PackageManager.ApplicationInfoFlags;
import android.content.pm.PackageManager.ComponentInfoFlags;
import android.content.pm.PackageManager.NameNotFoundException;
import android.content.pm.PackageManager.PackageInfoFlags;
import android.content.pm.PackageManager.ResolveInfoFlags;
import android.os.Process;
import android.os.UserHandle;

/** The package manager's getters since Android 13, whose flags are objects. */
final class PackageFlags {
    private PackageFlags() {}

    static void getters(Context context) throws Exception {
        final PackageManager manager = context.getPackageManager();
        final String own = context.getPackageName();
        same(PackageInfoFlags.of(1L << 40).getValue(), 1L << 40);

        final PackageInfo info = manager.getPackageInfo(own, PackageInfoFlags.of(PackageManager.GET_SERVICES));
        same(info.packageName + " " + info.versionName, own + " " + manager.getPackageInfo(own, 0).versionName);
        same(info.services.length, manager.getPackageInfo(own, PackageManager.GET_SERVICES).services.length);
        same(manager.getPackageInfo(own, PackageInfoFlags.of(0)).services, null); // the flags arrive
        same(manager.getPackageUid(own, PackageInfoFlags.of(0)), Process.myUid());
        same(manager.getApplicationInfo(own, ApplicationInfoFlags.of(0)).packageName, own);
        same(manager.getInstalledPackages(PackageInfoFlags.of(0)).get(0).packageName, own);
        same(manager.getInstalledApplications(ApplicationInfoFlags.of(0)).get(0).packageName, own);
        fails(NameNotFoundException.class, () -> manager.getPackageInfo("not.there", PackageInfoFlags.of(0)));
        fails(NameNotFoundException.class, () -> manager.getApplicationInfo("not.there", ApplicationInfoFlags.of(0)));
        fails(NameNotFoundException.class, () -> manager.getPackageUid("not.there", PackageInfoFlags.of(0)));

        final ComponentName activity = new ComponentName(context, MainActivity.class);
        final ComponentInfoFlags none = ComponentInfoFlags.of(0);
        same(manager.getActivityInfo(activity, none).name, MainActivity.class.getName());
        same(manager.getServiceInfo(new ComponentName(context, Counter.class), none).name, Counter.class.getName());
        same(manager.getReceiverInfo(new ComponentName(context, Declared.class), none).name, Declared.class.getName());
        fails(NameNotFoundException.class, () -> manager.getServiceInfo(activity, none));
        fails(NameNotFoundException.class, () -> manager.getProviderInfo(activity, none));
        same(manager.resolveContentProvider("not.there", none), null);

        final ResolveInfoFlags all = ResolveInfoFlags.of(0);
        final Intent main = new Intent(Intent.ACTION_MAIN).addCategory(Intent.CATEGORY_LAUNCHER).setPackage(own);
        same(manager.resolveActivity(main, all).activityInfo.name, MainActivity.class.getName());
        same(manager.queryIntentActivities(main, all).size(), 1);
        final Intent count = new Intent("axrb.test.COUNT").setPackage(own);
        same(manager.resolveService(count, all).serviceInfo.name, Counter.class.getName());
        same(manager.queryIntentServices(count, all).size(), 1);
        same(manager.queryBroadcastReceivers(new Intent("not.there"), all).size(), 0);

        same(UserHandle.getUserHandleForUid(Process.myUid()), Process.myUserHandle());
        same(UserHandle.getUserHandleForUid(1010123).toString(), "UserHandle{10}");
        same(UserHandle.getUserHandleForUid(1010123).equals(Process.myUserHandle()), false);
    }
}
