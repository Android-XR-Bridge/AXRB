package axrb.test.platform;

import static axrb.test.platform.MainActivity.fails;
import static axrb.test.platform.MainActivity.same;

import android.content.Context;
import android.content.Intent;
import android.content.pm.InstallSourceInfo;
import android.content.pm.PackageInstaller;
import android.content.pm.PackageManager;
import android.os.Parcel;
import java.io.IOException;
import java.security.MessageDigest;

/** What PackageManager says about certificates, installers and installations. */
final class Packages {
    private Packages() {}

    static void run(Context context) throws Exception {
        final PackageManager pm = context.getPackageManager();
        certificates(pm, context.getPackageName());
        installer(pm, context.getPackageName());
        // Nobody answers these.
        same(pm.queryIntentContentProviders(new Intent("axrb.test.NOTHING"), 0).size(), 0);
        same(pm.queryIntentActivityOptions(null, null, new Intent("axrb.test.NOTHING"), 0).size(), 0);
    }

    private static void certificates(PackageManager pm, String self) throws Exception {
        final byte[] certificate = pm.getPackageInfo(self, PackageManager.GET_SIGNING_CERTIFICATES).signingInfo.getSigningCertificateHistory()[0].toByteArray();
        final byte[] sha256 = MessageDigest.getInstance("SHA-256").digest(certificate);
        final int raw = PackageManager.CERT_INPUT_RAW_X509, hash = PackageManager.CERT_INPUT_SHA256;
        same(pm.hasSigningCertificate(self, certificate, raw), true);
        same(pm.hasSigningCertificate(self, sha256, hash), true);
        same(pm.hasSigningCertificate(android.os.Process.myUid(), sha256, hash), true);
        same(pm.hasSigningCertificate(android.os.Process.myUid() + 1, sha256, hash), false);
        same(pm.hasSigningCertificate(self, sha256, raw), false);
        same(pm.hasSigningCertificate(self, certificate, hash), false);
        same(pm.hasSigningCertificate(self, sha256, 7), false);
        same(pm.hasSigningCertificate("axrb.test.nothing", sha256, hash), false);
        sha256[5]++;
        same(pm.hasSigningCertificate(self, sha256, hash), false);
        same(pm.hasSigningCertificate(self, new byte[0], hash), false);
    }

    private static void installer(PackageManager pm, String self) throws Exception {
        final InstallSourceInfo source = pm.getInstallSourceInfo(self);
        same(source.getInstallingPackageName(), pm.getInstallerPackageName(self));
        same(source.getInitiatingPackageName(), null);
        same(source.getOriginatingPackageName(), null);
        final Parcel parcel = Parcel.obtain();
        parcel.writeParcelable(source, 0);
        parcel.setDataPosition(0);
        same(((InstallSourceInfo) parcel.readParcelable(Packages.class.getClassLoader())).getInstallingPackageName(), source.getInstallingPackageName());
        parcel.recycle();
        fails(PackageManager.NameNotFoundException.class, () -> pm.getInstallSourceInfo("axrb.test.nothing"));
        final PackageInstaller installer = pm.getPackageInstaller();
        same(installer.getAllSessions().size() + installer.getMySessions().size(), 0);
        same(installer.getSessionInfo(1), null);
        fails(IOException.class, () -> installer.createSession(new PackageInstaller.SessionParams(PackageInstaller.SessionParams.MODE_FULL_INSTALL)));
    }
}
