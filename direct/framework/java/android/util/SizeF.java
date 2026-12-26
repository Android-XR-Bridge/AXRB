package android.util;

import android.os.Parcel;
import android.os.Parcelable;

public final class SizeF implements Parcelable {
    private final float mWidth;
    private final float mHeight;

    public SizeF(float width, float height) {
        mWidth = width;
        mHeight = height;
    }

    public float getWidth() {
        return mWidth;
    }

    public float getHeight() {
        return mHeight;
    }

    @Override
    public boolean equals(Object obj) {
        if (this == obj) return true;
        if (obj instanceof SizeF) {
            SizeF other = (SizeF) obj;
            return mWidth == other.mWidth && mHeight == other.mHeight;
        }
        return false;
    }

    @Override
    public String toString() {
        return mWidth + "x" + mHeight;
    }

    @Override
    public int hashCode() {
        return Float.floatToIntBits(mWidth) ^ Float.floatToIntBits(mHeight);
    }

    public static final Parcelable.Creator<SizeF> CREATOR = new Parcelable.Creator<SizeF>() {
        @Override
        public SizeF createFromParcel(Parcel in) {
            final float width = in.readFloat();
            return new SizeF(width, in.readFloat());
        }

        @Override
        public SizeF[] newArray(int size) {
            return new SizeF[size];
        }
    };

    @Override
    public int describeContents() {
        return 0;
    }

    @Override
    public void writeToParcel(Parcel out, int flags) {
        out.writeFloat(getWidth());
        out.writeFloat(getHeight());
    }
}
