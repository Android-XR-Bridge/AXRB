package android.graphics.drawable;

import android.content.Context;
import android.content.res.ColorStateList;
import android.graphics.Bitmap;
import android.graphics.BitmapFactory;
import android.graphics.PorterDuff;
import android.net.Uri;
import android.os.Handler;
import android.os.Message;
import android.os.Parcel;
import android.os.Parcelable;
import android.util.Log;
import java.io.InputStream;

/** An image source (resource, bitmap, compressed data, file path or URI) that is loaded on demand. */
public final class Icon implements Parcelable {
    private static final String TAG = "Icon";

    public static final int TYPE_BITMAP = 1;
    public static final int TYPE_RESOURCE = 2;
    public static final int TYPE_DATA = 3;
    public static final int TYPE_URI = 4;
    public static final int TYPE_ADAPTIVE_BITMAP = 5;
    public static final int TYPE_URI_ADAPTIVE_BITMAP = 6;

    public static final Parcelable.Creator<Icon> CREATOR = new Parcelable.Creator<Icon>() {
        public Icon createFromParcel(Parcel in) {
            Icon icon = new Icon(in.readInt());
            switch (icon.mType) {
                case TYPE_BITMAP:
                case TYPE_ADAPTIVE_BITMAP: {
                    int w = in.readInt();
                    int h = in.readInt();
                    int[] pixels = in.createIntArray();
                    icon.mBitmap = Bitmap.createBitmap(pixels, w, h, Bitmap.Config.ARGB_8888);
                    break;
                }
                case TYPE_RESOURCE:
                    icon.mString = in.readString();
                    icon.mInt = in.readInt();
                    break;
                case TYPE_DATA:
                    icon.mData = in.createByteArray();
                    icon.mInt = 0;
                    icon.mDataLength = icon.mData.length;
                    break;
                default:
                    icon.mString = in.readString();
            }
            if (in.readInt() != 0) icon.mTint = ColorStateList.valueOf(in.readInt());
            return icon;
        }

        public Icon[] newArray(int size) {
            return new Icon[size];
        }
    };

    public interface OnDrawableLoadedListener {
        void onDrawableLoaded(Drawable d);
    }

    private final int mType;
    private Bitmap mBitmap;
    private byte[] mData;
    private int mDataLength;
    private String mString; // resource package, or URI / path text
    private int mInt; // resource id, or data offset
    private ColorStateList mTint;
    private PorterDuff.Mode mTintMode = PorterDuff.Mode.SRC_IN;

    private Icon(int type) {
        mType = type;
    }

    public static Icon createWithResource(Context context, int resId) {
        if (context == null) throw new IllegalArgumentException("Context must not be null.");
        return createWithResource(context.getPackageName(), resId);
    }

    public static Icon createWithResource(String resPackage, int resId) {
        if (resPackage == null) throw new IllegalArgumentException("Resource package name must not be null.");
        Icon icon = new Icon(TYPE_RESOURCE);
        icon.mString = resPackage;
        icon.mInt = resId;
        return icon;
    }

    public static Icon createWithBitmap(Bitmap bits) {
        if (bits == null) throw new IllegalArgumentException("Bitmap must not be null.");
        Icon icon = new Icon(TYPE_BITMAP);
        icon.mBitmap = bits;
        return icon;
    }

    public static Icon createWithAdaptiveBitmap(Bitmap bits) {
        if (bits == null) throw new IllegalArgumentException("Bitmap must not be null.");
        Icon icon = new Icon(TYPE_ADAPTIVE_BITMAP);
        icon.mBitmap = bits;
        return icon;
    }

    public static Icon createWithData(byte[] data, int offset, int length) {
        if (data == null) throw new IllegalArgumentException("Data must not be null.");
        Icon icon = new Icon(TYPE_DATA);
        icon.mData = data;
        icon.mInt = offset;
        icon.mDataLength = length;
        return icon;
    }

    public static Icon createWithContentUri(String uri) {
        if (uri == null) throw new IllegalArgumentException("Uri must not be null.");
        Icon icon = new Icon(TYPE_URI);
        icon.mString = uri;
        return icon;
    }

    public static Icon createWithContentUri(Uri uri) {
        if (uri == null) throw new IllegalArgumentException("Uri must not be null.");
        return createWithContentUri(uri.toString());
    }

    public static Icon createWithAdaptiveBitmapContentUri(String uri) {
        if (uri == null) throw new IllegalArgumentException("Uri must not be null.");
        Icon icon = new Icon(TYPE_URI_ADAPTIVE_BITMAP);
        icon.mString = uri;
        return icon;
    }

    public static Icon createWithAdaptiveBitmapContentUri(Uri uri) {
        if (uri == null) throw new IllegalArgumentException("Uri must not be null.");
        return createWithAdaptiveBitmapContentUri(uri.toString());
    }

    public static Icon createWithFilePath(String path) {
        if (path == null) throw new IllegalArgumentException("Path must not be null.");
        Icon icon = new Icon(TYPE_URI);
        icon.mString = Uri.fromFile(new java.io.File(path)).toString();
        return icon;
    }

    public int getType() {
        return mType;
    }

    public int getResId() {
        if (mType != TYPE_RESOURCE) throw new IllegalStateException("called getResId() on " + this);
        return mInt;
    }

    public String getResPackage() {
        if (mType != TYPE_RESOURCE) throw new IllegalStateException("called getResPackage() on " + this);
        return mString;
    }

    public Uri getUri() {
        if (mType != TYPE_URI && mType != TYPE_URI_ADAPTIVE_BITMAP) {
            throw new IllegalStateException("called getUri() on " + this);
        }
        return Uri.parse(mString);
    }

    public Icon setTint(int tint) {
        return setTintList(ColorStateList.valueOf(tint));
    }

    public Icon setTintList(ColorStateList tintList) {
        mTint = tintList;
        return this;
    }

    public Icon setTintMode(PorterDuff.Mode mode) {
        mTintMode = mode;
        return this;
    }

    /** Loads the image; null if it cannot be loaded. May block, so prefer a background thread. */
    public Drawable loadDrawable(Context context) {
        Drawable d = loadDrawableInner(context);
        if (d != null && mTint != null) {
            d = d.mutate();
            d.setTintList(mTint);
            d.setTintMode(mTintMode);
        }
        return d;
    }

    private Drawable loadDrawableInner(Context context) {
        try {
            switch (mType) {
                case TYPE_BITMAP:
                case TYPE_ADAPTIVE_BITMAP:
                    return new BitmapDrawable(context.getResources(), mBitmap);
                case TYPE_RESOURCE: {
                    Context c = context;
                    if (!mString.isEmpty() && !mString.equals(context.getPackageName())) {
                        c = context.createPackageContext(mString, 0);
                    }
                    return c.getResources().getDrawable(mInt, context.getTheme());
                }
                case TYPE_DATA: {
                    Bitmap b = BitmapFactory.decodeByteArray(mData, mInt, mDataLength);
                    return b != null ? new BitmapDrawable(context.getResources(), b) : null;
                }
                default: {
                    Uri uri = getUri();
                    Bitmap b;
                    if ("file".equals(uri.getScheme())) {
                        b = BitmapFactory.decodeFile(uri.getPath());
                    } else {
                        InputStream is = context.getContentResolver().openInputStream(uri);
                        try {
                            b = BitmapFactory.decodeStream(is);
                        } finally {
                            if (is != null) is.close();
                        }
                    }
                    return b != null ? new BitmapDrawable(context.getResources(), b) : null;
                }
            }
        } catch (Exception e) {
            Log.w(TAG, "cannot load " + this, e);
            return null;
        }
    }

    public void loadDrawableAsync(final Context context, final OnDrawableLoadedListener listener,
            final Handler handler) {
        new Thread(new Runnable() {
            public void run() {
                final Drawable d = loadDrawable(context);
                handler.post(new Runnable() {
                    public void run() {
                        listener.onDrawableLoaded(d);
                    }
                });
            }
        }, "Icon loader").start();
    }

    public void loadDrawableAsync(final Context context, final Message andThen) {
        new Thread(new Runnable() {
            public void run() {
                andThen.obj = loadDrawable(context);
                andThen.sendToTarget();
            }
        }, "Icon loader").start();
    }

    public int describeContents() {
        return 0;
    }

    public void writeToParcel(Parcel dest, int flags) {
        dest.writeInt(mType);
        switch (mType) {
            case TYPE_BITMAP:
            case TYPE_ADAPTIVE_BITMAP: {
                int w = mBitmap.getWidth();
                int h = mBitmap.getHeight();
                int[] pixels = new int[w * h];
                mBitmap.getPixels(pixels, 0, w, 0, 0, w, h);
                dest.writeInt(w);
                dest.writeInt(h);
                dest.writeIntArray(pixels);
                break;
            }
            case TYPE_RESOURCE:
                dest.writeString(mString);
                dest.writeInt(mInt);
                break;
            case TYPE_DATA:
                dest.writeByteArray(mData, mInt, mDataLength);
                break;
            default:
                dest.writeString(mString);
        }
        // Only the default tint color is carried over.
        if (mTint != null) {
            dest.writeInt(1);
            dest.writeInt(mTint.getDefaultColor());
        } else {
            dest.writeInt(0);
        }
    }

    @Override
    public String toString() {
        StringBuilder sb = new StringBuilder("Icon(typ=");
        switch (mType) {
            case TYPE_BITMAP:
            case TYPE_ADAPTIVE_BITMAP:
                sb.append(mType == TYPE_BITMAP ? "BITMAP" : "BITMAP_MASKABLE").append(" size=")
                        .append(mBitmap.getWidth()).append('x').append(mBitmap.getHeight());
                break;
            case TYPE_RESOURCE:
                sb.append("RESOURCE pkg=").append(mString).append(" id=0x").append(Integer.toHexString(mInt));
                break;
            case TYPE_DATA:
                sb.append("DATA len=").append(mDataLength);
                break;
            default:
                sb.append("URI uri=").append(mString);
        }
        return sb.append(')').toString();
    }
}
