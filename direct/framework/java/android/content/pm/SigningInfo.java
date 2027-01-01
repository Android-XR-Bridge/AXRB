package android.content.pm;

import android.os.Parcel;
import android.os.Parcelable;

/** The certificates an app is signed with. */
public final class SigningInfo implements Parcelable {
    private final Signature[] mSigners;

    public SigningInfo() {
        this(new Signature[0]);
    }

    public SigningInfo(SigningInfo orig) {
        this(orig.mSigners);
    }

    /** @hide */
    public SigningInfo(Signature[] signers) {
        mSigners = signers;
    }

    public boolean hasMultipleSigners() {
        return mSigners.length > 1;
    }

    public boolean hasPastSigningCertificates() {
        return false;
    }

    public Signature[] getSigningCertificateHistory() {
        return hasMultipleSigners() ? null : mSigners.clone();
    }

    public Signature[] getApkContentsSigners() {
        return mSigners.clone();
    }

    @Override
    public int describeContents() {
        return 0;
    }

    @Override
    public void writeToParcel(Parcel dest, int parcelableFlags) {
        dest.writeInt(mSigners.length);
        for (Signature s : mSigners) dest.writeByteArray(s.toByteArray());
    }

    public static final Parcelable.Creator<SigningInfo> CREATOR = new Parcelable.Creator<SigningInfo>() {
        public SigningInfo createFromParcel(Parcel source) {
            final Signature[] signers = new Signature[source.readInt()];
            for (int i = 0; i < signers.length; i++) signers[i] = new Signature(source.createByteArray());
            return new SigningInfo(signers);
        }

        public SigningInfo[] newArray(int size) {
            return new SigningInfo[size];
        }
    };
}
