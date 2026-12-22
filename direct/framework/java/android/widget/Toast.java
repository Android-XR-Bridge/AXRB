package android.widget;

import android.content.Context;
import android.graphics.drawable.GradientDrawable;
import android.os.Handler;
import android.os.Looper;
import android.util.Log;
import android.view.Gravity;
import android.view.View;
import android.view.ViewGroup;
import android.view.WindowManager;
import android.view.WindowManagerGlobal;
import android.view.WindowManagerImpl;
import java.util.ArrayDeque;

/** A short message at the bottom of the display, one at a time. */
public class Toast {
    public static final int LENGTH_SHORT = 0;
    public static final int LENGTH_LONG = 1;

    private static final Handler sHandler = new Handler(Looper.getMainLooper());
    private static final ArrayDeque<Toast> sQueue = new ArrayDeque<Toast>();  // the first one is showing

    private final Context mContext;
    private View mView;
    private CharSequence mText;
    private int mDuration;
    private int mGravity = Gravity.BOTTOM | Gravity.CENTER_HORIZONTAL;
    private int mX;
    private int mY;
    private final Runnable mEnd = new Runnable() {
        public void run() {
            end();
        }
    };

    public Toast(Context context) {
        mContext = context;
        mY = Math.round(64 * context.getResources().getDisplayMetrics().density);
    }

    public static Toast makeText(Context context, CharSequence text, int duration) {
        final Toast t = new Toast(context);
        t.mText = text;
        t.mDuration = duration;
        return t;
    }

    public static Toast makeText(Context context, int resId, int duration) {
        return makeText(context, context.getResources().getText(resId), duration);
    }

    public void show() {
        Log.i("Toast", mText != null ? mText.toString() : String.valueOf(mView));
        sHandler.post(new Runnable() {
            public void run() {
                if (!WindowManagerGlobal.getInstance().hasSurface() || sQueue.contains(Toast.this)) return;
                sQueue.add(Toast.this);
                if (sQueue.peek() == Toast.this) begin();
            }
        });
    }

    public void cancel() {
        sHandler.post(new Runnable() {
            public void run() {
                if (sQueue.peek() == Toast.this) {
                    end();
                } else {
                    sQueue.remove(Toast.this);
                }
            }
        });
    }

    private void begin() {
        if (mView == null) mView = defaultView();
        final WindowManager.LayoutParams p = new WindowManager.LayoutParams();
        p.width = p.height = ViewGroup.LayoutParams.WRAP_CONTENT;
        p.type = WindowManager.LayoutParams.TYPE_TOAST;
        p.flags = WindowManager.LayoutParams.FLAG_NOT_FOCUSABLE | WindowManager.LayoutParams.FLAG_NOT_TOUCHABLE;
        p.format = android.graphics.PixelFormat.TRANSLUCENT;
        p.gravity = mGravity;
        p.x = mX;
        p.y = mY;
        p.setTitle("Toast");
        if (mView.getParent() == null) new WindowManagerImpl(mContext).addView(mView, p);
        sHandler.postDelayed(mEnd, mDuration == LENGTH_LONG ? 3500 : 2000);
    }

    private void end() {
        sHandler.removeCallbacks(mEnd);
        if (sQueue.peek() != this) return;
        sQueue.remove();
        if (mView.getParent() != null) new WindowManagerImpl(mContext).removeViewImmediate(mView);
        if (!sQueue.isEmpty()) sQueue.peek().begin();
    }

    private View defaultView() {
        final float d = mContext.getResources().getDisplayMetrics().density;
        final TextView text = new TextView(mContext);
        final GradientDrawable shape = new GradientDrawable();
        shape.setColor(0xE6323232);
        shape.setCornerRadius(24 * d);
        text.setBackground(shape);
        text.setPadding(Math.round(24 * d), Math.round(14 * d), Math.round(24 * d), Math.round(14 * d));
        text.setTextColor(0xFFFFFFFF);
        text.setTextSize(14);
        text.setMaxLines(2);
        text.setText(mText);
        return text;
    }

    public void setText(CharSequence text) {
        mText = text;
        if (mView instanceof TextView) ((TextView) mView).setText(text);
    }

    public void setText(int resId) {
        setText(mContext.getText(resId));
    }

    @Deprecated
    public void setView(View view) {
        mView = view;
    }

    @Deprecated
    public View getView() {
        return mView;
    }

    public void setDuration(int duration) {
        mDuration = duration;
    }

    public int getDuration() {
        return mDuration;
    }

    public void setGravity(int gravity, int xOffset, int yOffset) {
        mGravity = gravity;
        mX = xOffset;
        mY = yOffset;
    }

    public int getGravity() {
        return mGravity;
    }

    public int getXOffset() {
        return mX;
    }

    public int getYOffset() {
        return mY;
    }

    public void setMargin(float horizontalMargin, float verticalMargin) {}
}
