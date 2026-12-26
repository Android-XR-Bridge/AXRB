package android.content.pm;

import android.os.Parcel;
import android.os.Parcelable;

/** Who installed an app. Nobody known, for an app that was given to the runtime as a file. */
public final class InstallSourceInfo implements Parcelable {
    private final String mInitiating;
    private final String mOriginating;
    private final String mInstalling;

    /** @hide */
    public InstallSourceInfo(String initiating, String originating, String installing) {
        mInitiating = initiating;
        mOriginating = originating;
        mInstalling = installing;
    }

    public String getInitiatingPackageName() {
        return mInitiating;
    }

    public SigningInfo getInitiatingPackageSigningInfo() {
        return null;
    }

    public String getOriginatingPackageName() {
        return mOriginating;
    }

    public String getInstallingPackageName() {
        return mInstalling;
    }

    public String getUpdateOwnerPackageName() {
        return null;
    }

    public int getPackageSource() {
        return 0;  // PackageInstaller.PACKAGE_SOURCE_UNSPECIFIED
    }

    @Override
    public int describeContents() {
        return 0;
    }

    @Override
    public void writeToParcel(Parcel dest, int flags) {
        dest.writeString(mInitiating);
        dest.writeString(mOriginating);
        dest.writeString(mInstalling);
    }

    public static final Parcelable.Creator<InstallSourceInfo> CREATOR = new Parcelable.Creator<InstallSourceInfo>() {
        @Override
        public InstallSourceInfo createFromParcel(Parcel source) {
            return new InstallSourceInfo(source.readString(), source.readString(), source.readString());
        }

        @Override
        public InstallSourceInfo[] newArray(int size) {
            return new InstallSourceInfo[size];
        }
    };
}
