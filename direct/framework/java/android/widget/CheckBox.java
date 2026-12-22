package android.widget;

import android.content.Context;
import android.graphics.Canvas;
import android.graphics.Paint;
import android.util.AttributeSet;
import android.view.Gravity;

/** Widget.Material.CompoundButton.CheckBox: an 18dp box in a 32dp square before the text. */
public class CheckBox extends CompoundButton {
    private final int mAccent = themeColor(getContext(), android.R.attr.colorAccent, 0xFF009688);
    private final int mNormal = themeColor(getContext(), android.R.attr.colorControlNormal, 0x8A000000);
    private final Paint mPaint = new Paint(Paint.ANTI_ALIAS_FLAG);

    public CheckBox(Context context) {
        this(context, null);
    }

    public CheckBox(Context context, AttributeSet attrs) {
        this(context, attrs, 0);
    }

    public CheckBox(Context context, AttributeSet attrs, int defStyleAttr) {
        super(context, attrs, defStyleAttr);
        final float d = getResources().getDisplayMetrics().density;
        setMinimumWidth(0);
        setMinimumHeight(Math.round(32 * d));
        setPadding(Math.round(32 * d), 0, 0, 0);
        setGravity(Gravity.CENTER_VERTICAL | Gravity.START);
        setAllCaps(false);
        setTypeface(null);
        setTextColor(themeColor(context, android.R.attr.textColorPrimary, TEXT_PRIMARY));
        readViewAttributes(attrs, defStyleAttr, 0);
        readTextAttributes(attrs, defStyleAttr, 0);
    }

    @Override
    protected void onDraw(Canvas canvas) {
        final float d = getResources().getDisplayMetrics().density;
        final float left = 7 * d, top = getHeight() / 2f - 9 * d, size = 18 * d;
        mPaint.setColor(!isEnabled() ? 0x42000000 : isChecked() ? mAccent : mNormal);
        mPaint.setStyle(isChecked() ? Paint.Style.FILL : Paint.Style.STROKE);
        mPaint.setStrokeWidth(2 * d);
        final float inset = isChecked() ? 0 : d;
        canvas.drawRoundRect(left + inset, top + inset, left + size - inset, top + size - inset, 2 * d, 2 * d, mPaint);
        if (isChecked()) {
            mPaint.setColor(0xFFFFFFFF);
            canvas.drawLine(left + 3.5f * d, top + 9 * d, left + 7.5f * d, top + 13 * d, mPaint);
            canvas.drawLine(left + 7.5f * d, top + 13 * d, left + 15 * d, top + 5 * d, mPaint);
        }
        drawText(canvas);
    }
}
