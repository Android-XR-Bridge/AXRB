package android.widget;

import android.content.Context;
import android.util.AttributeSet;

public class ImageButton extends ImageView {
    public ImageButton(Context context) {
        this(context, null);
    }

    public ImageButton(Context context, AttributeSet attrs) {
        this(context, attrs, 0);
    }

    public ImageButton(Context context, AttributeSet attrs, int defStyleAttr) {
        super(context, attrs, defStyleAttr);
        setFocusable(true);
        setClickable(true);
        final int inset = Math.round(8 * getResources().getDisplayMetrics().density);
        setPadding(inset, inset, inset, inset);
        setScaleType(ScaleType.CENTER);
        readViewAttributes(attrs, defStyleAttr, 0);
        readImageAttributes(attrs, defStyleAttr, 0);
    }
}
