package android.widget;

import android.content.Context;
import android.util.AttributeSet;

/** Scrolls its one child horizontally. */
public class HorizontalScrollView extends ScrollingFrame {
    public HorizontalScrollView(Context context) {
        this(context, null);
    }

    public HorizontalScrollView(Context context, AttributeSet attrs) {
        this(context, attrs, 0);
    }

    public HorizontalScrollView(Context context, AttributeSet attrs, int defStyleAttr) {
        this(context, attrs, defStyleAttr, 0);
    }

    public HorizontalScrollView(Context context, AttributeSet attrs, int defStyleAttr, int defStyleRes) {
        super(context, attrs, defStyleAttr, defStyleRes, false);
        final android.content.res.TypedArray a = context.obtainStyledAttributes(attrs,
                new int[] {android.R.attr.fillViewport}, defStyleAttr, defStyleRes);
        setFillViewport(a.getBoolean(0, false));
        a.recycle();
    }
}
