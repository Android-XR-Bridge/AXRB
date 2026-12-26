package android.widget;

import android.content.Context;
import android.content.res.TypedArray;
import android.graphics.Canvas;
import android.graphics.Paint;
import android.graphics.Rect;
import android.graphics.Typeface;
import android.text.InputType;
import android.text.TextPaint;
import android.util.AttributeSet;
import android.util.TypedValue;
import android.view.Gravity;
import android.view.View;
import java.util.ArrayList;
import java.util.Arrays;
import java.util.HashMap;
import java.util.Locale;

/**
 * Displays text with line breaks at '\n' and word wrapping to the available
 * width. Defaults follow Widget.Material.TextView under a light theme
 * (TextAppearance.Material.Small: 14sp, textColorSecondary).
 */
public class TextView extends View {
    /** ?android:textColorSecondary on Theme.Material.Light (secondary_text_default_material_light). */
    static final int DEFAULT_TEXT_COLOR = 0x8A000000;

    private CharSequence mText = "";
    private CharSequence mHint;
    private int mTextColor = DEFAULT_TEXT_COLOR;
    private int mHintColor = 0x61000000;
    private int mGravity = Gravity.TOP | Gravity.START;
    private boolean mAllCaps;
    private int mMaxLines = Integer.MAX_VALUE;
    private int mMinLines;
    private boolean mSingleLine;
    private float mSpacingMult = 1f;
    private float mSpacingAdd;
    final TextPaint mTextPaint = new TextPaint(Paint.ANTI_ALIAS_FLAG);

    private ArrayList<String> mLines = new ArrayList<String>();
    /** Where each line starts in the displayed text. */
    private ArrayList<Integer> mLineStarts = new ArrayList<Integer>();
    private int mLayoutWidth = -1;
    // What the lines were made of, and where wrap() broke each of its paragraphs. Without a look for a short text:
    // making its lines again is no more work than this.
    private static final int SHORT_TEXT = 100;
    private String mLayoutText;
    private Object mLayoutLook;
    private HashMap<String, int[]> mParagraphs;
    private boolean mDrawAllLines;

    public TextView(Context context) {
        this(context, null);
    }

    public TextView(Context context, AttributeSet attrs) {
        this(context, attrs, android.R.attr.textViewStyle);
    }

    public TextView(Context context, AttributeSet attrs, int defStyleAttr) {
        this(context, attrs, defStyleAttr, 0);
    }

    public TextView(Context context, AttributeSet attrs, int defStyleAttr, int defStyleRes) {
        super(context, attrs, defStyleAttr, defStyleRes);
        initTextSize(context);
        readTextAttributes(attrs, defStyleAttr, defStyleRes);
    }

    /** Applies the text attributes the layout or style sets; the rest keep their values. */
    final void readTextAttributes(AttributeSet attrs, int defStyleAttr, int defStyleRes) {
        final Context context = getContext();
        final TypedArray a = context.obtainStyledAttributes(attrs, android.R.styleable.TextView,
                defStyleAttr, defStyleRes);
        // The appearance comes first: attributes of the view itself win.
        final int appearance = a.getResourceId(android.R.styleable.TextView_textAppearance, 0);
        if (appearance != 0) setTextAppearance(appearance);
        String family = null;
        int style = -1;
        CharSequence text = null;
        for (int i = 0, n = a.getIndexCount(); i < n; i++) {
            final int attr = a.getIndex(i);
            switch (attr) {
                case android.R.styleable.TextView_text:
                    text = a.getText(attr);
                    break;
                case android.R.styleable.TextView_hint: {
                    final CharSequence hint = a.getText(attr);
                    if (hint != null) setHint(hint);
                    break;
                }
                case android.R.styleable.TextView_textSize: {
                    final int size = a.getDimensionPixelSize(attr, -1);
                    if (size > 0) setTextSize(TypedValue.COMPLEX_UNIT_PX, size);
                    break;
                }
                case android.R.styleable.TextView_textColor: {
                    final int color = a.getColor(attr, 0);
                    if (color != 0) setTextColor(color);
                    break;
                }
                case android.R.styleable.TextView_textColorHint: {
                    final int color = a.getColor(attr, 0);
                    if (color != 0) setHintTextColor(color);
                    break;
                }
                case android.R.styleable.TextView_textColorHighlight:
                    setHighlightColor(a.getColor(attr, mHighlightColor));
                    break;
                case android.R.styleable.TextView_textStyle:
                    style = a.getInt(attr, Typeface.NORMAL);
                    break;
                case android.R.styleable.TextView_typeface: {
                    final String[] families = {null, "sans-serif", "serif", "monospace"};
                    final int index = a.getInt(attr, 0);
                    if (family == null && index > 0 && index < families.length) family = families[index];
                    break;
                }
                case android.R.styleable.TextView_fontFamily: {
                    final String name = a.getString(attr);
                    if (name != null && !name.startsWith("res/")) family = name;
                    break;
                }
                case android.R.styleable.TextView_textAllCaps:
                    setAllCaps(a.getBoolean(attr, false));
                    break;
                case android.R.styleable.TextView_gravity:
                    setGravity(a.getInt(attr, mGravity));
                    break;
                case android.R.styleable.TextView_maxLines:
                    setMaxLines(a.getInt(attr, Integer.MAX_VALUE));
                    break;
                case android.R.styleable.TextView_minLines:
                    setMinLines(a.getInt(attr, 0));
                    break;
                case android.R.styleable.TextView_lines:
                    setLines(a.getInt(attr, 1));
                    break;
                case android.R.styleable.TextView_lineSpacingExtra:
                    setLineSpacing(a.getDimension(attr, 0), mSpacingMult);
                    break;
                case android.R.styleable.TextView_lineSpacingMultiplier:
                    setLineSpacing(mSpacingAdd, a.getFloat(attr, 1f));
                    break;
                case android.R.styleable.TextView_maxLength: {
                    final int length = a.getInt(attr, -1);
                    if (length >= 0) {
                        setFilters(new android.text.InputFilter[] {new android.text.InputFilter.LengthFilter(length)});
                    }
                    break;
                }
                case android.R.styleable.TextView_inputType:
                    setInputType(a.getInt(attr, mInputType));
                    break;
                case android.R.styleable.TextView_imeOptions:
                    setImeOptions(a.getInt(attr, 0));
                    break;
                case android.R.styleable.TextView_password:
                    if (a.getBoolean(attr, false)) {
                        setInputType(InputType.TYPE_CLASS_TEXT | InputType.TYPE_TEXT_VARIATION_PASSWORD);
                    }
                    break;
                case android.R.styleable.TextView_cursorVisible:
                    setCursorVisible(a.getBoolean(attr, true));
                    break;
                case android.R.styleable.TextView_minWidth:
                    setMinimumWidth(a.getDimensionPixelSize(attr, 0));
                    break;
                case android.R.styleable.TextView_minHeight:
                    setMinimumHeight(a.getDimensionPixelSize(attr, 0));
                    break;
                default:
                    break;
            }
        }
        // After the input type, which decides the same thing.
        if (a.hasValue(android.R.styleable.TextView_singleLine)) {
            setSingleLine(a.getBoolean(android.R.styleable.TextView_singleLine, false));
        }
        a.recycle();
        if (family != null) {
            setTypeface(Typeface.create(family, Math.max(style, 0)));
        } else if (style >= 0) {
            setTypeface(getTypeface(), style);
        }
        if (text != null) setText(text);
    }

    public void setTextAppearance(int resId) {
        final TypedArray a = getContext().obtainStyledAttributes(resId, android.R.styleable.TextAppearance);
        final int size = a.getDimensionPixelSize(android.R.styleable.TextAppearance_textSize, -1);
        if (size > 0) setTextSize(TypedValue.COMPLEX_UNIT_PX, size);
        final int color = a.getColor(android.R.styleable.TextAppearance_textColor, 0);
        if (color != 0) setTextColor(color);
        final int style = a.getInt(android.R.styleable.TextAppearance_textStyle, -1);
        if (style >= 0) setTypeface(getTypeface(), style);
        if (a.hasValue(android.R.styleable.TextAppearance_textAllCaps)) {
            setAllCaps(a.getBoolean(android.R.styleable.TextAppearance_textAllCaps, false));
        }
        a.recycle();
    }

    public void setTextAppearance(Context context, int resId) {
        setTextAppearance(resId);
    }

    /** A colour of the context's theme. */
    static int themeColor(Context context, int attribute, int fallback) {
        final TypedArray a = context.obtainStyledAttributes(new int[] {attribute});
        final int color = a.getColor(0, fallback);
        a.recycle();
        return color;
    }

    private void initTextSize(Context context) {
        mTextPaint.setTextSize(TypedValue.applyDimension(TypedValue.COMPLEX_UNIT_SP, 14,
                context.getResources().getDisplayMetrics()));
    }

    // --- text -----------------------------------------------------------------

    public CharSequence getText() {
        return mText;
    }

    public int length() {
        return mText.length();
    }

    // Selection: kept here, as on Android (EditText exposes setting it).
    int mSelectionStart = -1;
    int mSelectionEnd = -1;

    public int getSelectionStart() {
        return Math.min(mSelectionStart, length());
    }

    public int getSelectionEnd() {
        return Math.min(mSelectionEnd, length());
    }

    public boolean hasSelection() {
        return getSelectionStart() >= 0 && getSelectionStart() != getSelectionEnd();
    }

    void updateSelection(int start, int end) {
        if (start == mSelectionStart && end == mSelectionEnd) return;
        mSelectionStart = start;
        mSelectionEnd = end;
        onSelectionChanged(start, end);
    }

    protected void onSelectionChanged(int selStart, int selEnd) {}

    public final void setText(CharSequence text) {
        setText(text, BufferType.NORMAL);
    }

    public void setText(CharSequence text, BufferType type) {
        if (text == null) text = "";
        CharSequence old = mText;
        if (mWatchers != null) {
            for (android.text.TextWatcher w : new ArrayList<android.text.TextWatcher>(mWatchers)) {
                w.beforeTextChanged(old, 0, old.length(), text.length());
            }
        }
        mText = text;
        textChanged();
        if (mWatchers != null) {
            for (android.text.TextWatcher w : new ArrayList<android.text.TextWatcher>(mWatchers)) {
                w.onTextChanged(text, 0, old.length(), text.length());
            }
            if (text instanceof android.text.Editable) {
                for (android.text.TextWatcher w : new ArrayList<android.text.TextWatcher>(mWatchers)) {
                    w.afterTextChanged((android.text.Editable) text);
                }
            }
        }
    }

    public final void setText(int resid) {
        setText(getContext().getResources().getText(resid));
    }

    public final void setText(char[] text, int start, int len) {
        setText(new String(text, start, len));
    }

    public final void append(CharSequence text) {
        append(text, 0, text.length());
    }

    public void append(CharSequence text, int start, int end) {
        setText(mText.toString() + text.subSequence(start, end));
    }

    public CharSequence getHint() {
        return mHint;
    }

    public final void setHint(CharSequence hint) {
        mHint = hint;
        if (mText.length() == 0) textChanged();
    }

    public enum BufferType {
        NORMAL, SPANNABLE, EDITABLE
    }

    public interface OnEditorActionListener {
        boolean onEditorAction(TextView v, int actionId, android.view.KeyEvent event);
    }

    private OnEditorActionListener mEditorActionListener;
    private final ArrayList<android.text.TextWatcher> mWatchers = new ArrayList<android.text.TextWatcher>();
    private android.text.InputFilter[] mFilters = new android.text.InputFilter[0];
    private int mInputType = InputType.TYPE_CLASS_TEXT;
    private int mImeOptions;
    private boolean mCursorVisible = true;
    private int mHighlightColor = 0x6633B5E5;

    public void setOnEditorActionListener(OnEditorActionListener l) {
        mEditorActionListener = l;
    }

    public void onEditorAction(int actionCode) {
        if (mEditorActionListener != null) mEditorActionListener.onEditorAction(this, actionCode, null);
    }

    public void addTextChangedListener(android.text.TextWatcher watcher) {
        if (!mWatchers.contains(watcher)) mWatchers.add(watcher);
    }

    public void removeTextChangedListener(android.text.TextWatcher watcher) {
        mWatchers.remove(watcher);
    }

    public void setFilters(android.text.InputFilter[] filters) {
        if (filters == null) throw new IllegalArgumentException();
        mFilters = filters;
    }

    public android.text.InputFilter[] getFilters() {
        return mFilters;
    }

    public void setInputType(int type) {
        mInputType = type;
        if (isEditor()) {
            final boolean multiLine = (type & (InputType.TYPE_MASK_CLASS | InputType.TYPE_TEXT_FLAG_MULTI_LINE))
                    == (InputType.TYPE_CLASS_TEXT | InputType.TYPE_TEXT_FLAG_MULTI_LINE);
            if (multiLine == mSingleLine) setSingleLine(!multiLine);
        }
        textChanged();
    }

    public int getInputType() {
        return mInputType;
    }

    public void setRawInputType(int type) {
        mInputType = type;
    }

    public void setImeOptions(int imeOptions) {
        mImeOptions = imeOptions;
    }

    public int getImeOptions() {
        return mImeOptions;
    }

    public void setCursorVisible(boolean visible) {
        mCursorVisible = visible;
        invalidate();
    }

    public boolean isCursorVisible() {
        return mCursorVisible;
    }

    public void setHighlightColor(int color) {
        mHighlightColor = color;
    }

    public int getHighlightColor() {
        return mHighlightColor;
    }

    public void setSelectAllOnFocus(boolean selectAllOnFocus) {}

    public void setHorizontallyScrolling(boolean whether) {}

    public void setTextIsSelectable(boolean selectable) {}

    public void setEllipsize(Object where) {}

    /** Whether the text is edited in place: lines are never cut off, and passwords are hidden. */
    boolean isEditor() {
        return false;
    }

    private boolean isPassword() {
        final int type = mInputType & (InputType.TYPE_MASK_CLASS | InputType.TYPE_MASK_VARIATION);
        return type == (InputType.TYPE_CLASS_TEXT | InputType.TYPE_TEXT_VARIATION_PASSWORD)
                || type == (InputType.TYPE_CLASS_NUMBER | InputType.TYPE_NUMBER_VARIATION_PASSWORD);
    }

    /** The text of an editor changed in place. */
    final void textChanged(int start, int before, int after, boolean notify) {
        textChanged();
        if (!notify) return;
        for (android.text.TextWatcher w : new ArrayList<android.text.TextWatcher>(mWatchers)) {
            w.onTextChanged(mText, start, before, after);
        }
        for (android.text.TextWatcher w : new ArrayList<android.text.TextWatcher>(mWatchers)) {
            w.afterTextChanged((android.text.Editable) mText);
        }
    }

    final void beforeTextChanged(int start, int before, int after) {
        for (android.text.TextWatcher w : new ArrayList<android.text.TextWatcher>(mWatchers)) {
            w.beforeTextChanged(mText, start, before, after);
        }
    }

    private void textChanged() {
        mLayoutWidth = -1;
        requestLayout();
        invalidate();
    }

    // --- appearance -----------------------------------------------------------

    public void setTextColor(int color) {
        mTextColor = color;
        invalidate();
    }

    public final int getCurrentTextColor() {
        return mTextColor;
    }

    public final void setHintTextColor(int color) {
        mHintColor = color;
        invalidate();
    }

    public void setTextSize(float size) {
        setTextSize(TypedValue.COMPLEX_UNIT_SP, size);
    }

    public void setTextSize(int unit, float size) {
        float px = TypedValue.applyDimension(unit, size, getContext().getResources().getDisplayMetrics());
        if (px != mTextPaint.getTextSize()) {
            mTextPaint.setTextSize(px);
            textChanged();
        }
    }

    public float getTextSize() {
        return mTextPaint.getTextSize();
    }

    public void setTypeface(Typeface tf) {
        if (mTextPaint.getTypeface() != tf) {
            mTextPaint.setTypeface(tf);
            textChanged();
        }
    }

    public void setTypeface(Typeface tf, int style) {
        setTypeface(style > 0 ? Typeface.create(tf, style) : tf);
    }

    public Typeface getTypeface() {
        return mTextPaint.getTypeface();
    }

    public TextPaint getPaint() {
        return mTextPaint;
    }

    public void setAllCaps(boolean allCaps) {
        mAllCaps = allCaps;
        textChanged();
    }

    public boolean isAllCaps() {
        return mAllCaps;
    }

    public void setGravity(int gravity) {
        if ((gravity & Gravity.RELATIVE_HORIZONTAL_GRAVITY_MASK) == 0) gravity |= Gravity.START;
        if ((gravity & Gravity.VERTICAL_GRAVITY_MASK) == 0) gravity |= Gravity.TOP;
        if (gravity != mGravity) {
            mGravity = gravity;
            invalidate();
            requestLayout();
        }
    }

    public int getGravity() {
        return mGravity;
    }

    public void setMaxLines(int maxLines) {
        mMaxLines = maxLines;
        textChanged();
    }

    public int getMaxLines() {
        return mMaxLines;
    }

    public void setMinLines(int minLines) {
        mMinLines = minLines;
        textChanged();
    }

    public void setLines(int lines) {
        mMinLines = lines;
        mMaxLines = lines;
        textChanged();
    }

    public void setSingleLine() {
        setSingleLine(true);
    }

    public void setSingleLine(boolean singleLine) {
        mSingleLine = singleLine;
        mMaxLines = singleLine ? 1 : Integer.MAX_VALUE;
        textChanged();
    }

    public boolean isSingleLine() {
        return mSingleLine;
    }

    public void setLineSpacing(float add, float mult) {
        mSpacingAdd = add;
        mSpacingMult = mult;
        textChanged();
    }

    public int getLineCount() {
        return mLines.size();
    }

    public int getLineHeight() {
        return Math.round(mTextPaint.getFontSpacing() * mSpacingMult + mSpacingAdd);
    }

    // --- layout ---------------------------------------------------------------

    private String displayText() {
        CharSequence t = mText.length() == 0 && mHint != null ? mHint : mText;
        String s = t.toString();
        if (t == mText && isEditor() && isPassword()) {
            final char[] dots = new char[s.length()];
            java.util.Arrays.fill(dots, '\u2022');
            return new String(dots);
        }
        return mAllCaps ? s.toUpperCase(Locale.getDefault()) : s;
    }

    /** Breaks the display text into lines no wider than `width` (<= 0: unlimited). */
    private void makeLines(int width) {
        final String s = displayText();
        // All that decides about the lines: an app can change the paint, or a text it has set, without telling.
        final Object look = s.length() < SHORT_TEXT ? null : Arrays.asList(width, mSingleLine, mMaxLines,
                mTextPaint.getTextSize(), mTextPaint.getTypeface(), mTextPaint.isFakeBoldText(),
                mTextPaint.getTextScaleX(), mTextPaint.getLetterSpacing());
        final boolean sameLook = look != null && look.equals(mLayoutLook);
        if (sameLook && s.equals(mLayoutText)) {
            mLayoutWidth = width;
            return;
        }
        final ArrayList<String> lines = new ArrayList<String>();
        final ArrayList<Integer> lineStarts = new ArrayList<Integer>();
        final HashMap<String, int[]> paragraphs = look == null ? null : new HashMap<String, int[]>();
        int start = 0;
        for (;;) {
            int nl = mSingleLine ? -1 : s.indexOf('\n', start);
            String para = nl < 0 ? s.substring(start) : s.substring(start, nl);
            if (mSingleLine) para = para.replace('\n', ' ');
            // Typing changes one paragraph; the others break where they did.
            int[] breaks = sameLook ? mParagraphs.get(para) : null;
            if (breaks == null) breaks = wrap(para, width);
            if (paragraphs != null) paragraphs.put(para, breaks);
            for (int i = 0; i < breaks.length; i += 2) {
                lines.add(para.substring(breaks[i], breaks[i + 1]));
                lineStarts.add(start + breaks[i]);
            }
            if (nl < 0) break;
            start = nl + 1;
        }
        while (lines.size() > mMaxLines && !isEditor()) {
            lines.remove(lines.size() - 1);
            lineStarts.remove(lineStarts.size() - 1);
        }
        mLines = lines;
        mLineStarts = lineStarts;
        mLayoutWidth = width;
        mLayoutText = s;
        mLayoutLook = look;
        mParagraphs = paragraphs;
        // The renderer draws a line with one of these characters inside as several, below each other.
        mDrawAllLines = look == null;
        for (int i = 0; i < s.length() - 1 && !mDrawAllLines; i++) {
            final char c = s.charAt(i);
            mDrawAllLines = c >= 0x0b && c <= 0x0d && s.charAt(i + 1) != '\n'
                    || c == 0x85 || c == 0x2028 || c == 0x2029;
        }
    }

    /** Where each line of the paragraph starts and ends. */
    private int[] wrap(String para, int width) {
        final int length = para.length();
        if (width <= 0 || mSingleLine || mTextPaint.measureText(para) <= width) return new int[] {0, length};
        // A line takes as many characters as measure no more than `width`. Measuring it again for each of them takes
        // long, so the widths that they have in the paragraph tell up to where it certainly fits.
        final float[] widths = new float[length];
        mTextPaint.getTextWidths(para, widths);
        final float scale = mTextPaint.getTextScaleX();
        final float em = mTextPaint.getTextSize() * scale;
        final float spacing = mTextPaint.getLetterSpacing() * em;
        boolean plain = true;
        for (int i = 0; i < length; i++) {
            final char c = para.charAt(i);
            // Up to the next tab stop, which depends on where the line starts: 4 em, on macOS 28 pixels.
            if (c == '\t') widths[i] = Math.max(4 * em, 28 * scale) + spacing;
            else if (plain) plain = isPlain(c);
        }
        // How much wider than the sum of these widths a line can be. Between plain characters there is only kerning
        // (up to 0.3 em). Others change their shape where a line starts or ends.
        final float slack = plain ? em / 2 : 4 * em;
        int[] breaks = new int[16];
        int count = 0;
        int lineStart = 0;
        while (lineStart < length) {
            // The rest of a cluster (an emoji made of several, say) that the line before has cut.
            for (int i = lineStart; i < length && widths[i] == 0; i++) widths[i] = em + spacing;
            int lastBreak = -1;
            int end = lineStart;
            float sum = 0;
            int inCluster = 0;  // characters after a cluster's first: until it is complete, they can show one by one
            while (end < length) {
                int next = end + 1;
                inCluster = widths[end] == 0 ? inCluster + 1 : 0;
                sum += widths[end] == 0 ? spacing : Math.max(widths[end], 0);
                if (!(sum + inCluster * em + slack <= width)
                        && mTextPaint.measureText(para, lineStart, next) > width) break;
                if (para.charAt(end) == ' ') lastBreak = next;
                end = next;
            }
            int cut = end >= length ? length : lastBreak > lineStart ? lastBreak : Math.max(end, lineStart + 1);
            int lineEnd = cut;
            while (end < length && lineEnd > lineStart && para.charAt(lineEnd - 1) == ' ') lineEnd--;
            if (count == breaks.length) breaks = Arrays.copyOf(breaks, count * 2);
            breaks[count++] = lineStart;
            breaks[count++] = lineEnd;
            lineStart = cut;
            while (lineStart < length && para.charAt(lineStart) == ' ') lineStart++;
        }
        return Arrays.copyOf(breaks, count);
    }

    /** Whether `c` is as wide in any text, but for kerning: Latin, Cyrillic, punctuation, Chinese, Japanese, Korean. */
    private static boolean isPlain(char c) {
        return c >= ' ' && c < 0x7f || c >= 0xa0 && c < 0x180 && c != 0xad || c >= 0x400 && c < 0x483
                || c >= 0x2010 && c < 0x2028 || c >= 0x3001 && c < 0x302a || c >= 0x3041 && c < 0x3097
                || c >= 0x30a0 && c < 0x3100 || c >= 0x4e00 && c < 0xa000 || c >= 0xac00 && c < 0xd7a4;
    }

    private int desiredWidth() {
        int widest = 0;
        String s = displayText();
        int start = 0;
        for (;;) {
            int nl = mSingleLine ? -1 : s.indexOf('\n', start);
            String para = nl < 0 ? s.substring(start) : s.substring(start, nl);
            widest = Math.max(widest, (int) Math.ceil(mTextPaint.measureText(para)));
            if (nl < 0) break;
            start = nl + 1;
        }
        return widest;
    }

    private int textHeight(int lineCount) {
        if (lineCount == 0) lineCount = 1;
        Paint.FontMetrics fm = mTextPaint.getFontMetrics();
        int first = (int) Math.ceil(fm.bottom - fm.top);
        int rest = lineCount > 1 ? (lineCount - 1) * getLineHeight() : 0;
        return first + rest;
    }

    @Override
    protected void onMeasure(int widthMeasureSpec, int heightMeasureSpec) {
        int widthMode = MeasureSpec.getMode(widthMeasureSpec);
        int heightMode = MeasureSpec.getMode(heightMeasureSpec);
        int widthSize = MeasureSpec.getSize(widthMeasureSpec);
        int heightSize = MeasureSpec.getSize(heightMeasureSpec);
        int padH = getPaddingLeft() + getPaddingRight();
        int padV = getPaddingTop() + getPaddingBottom();

        int width;
        if (widthMode == MeasureSpec.EXACTLY) {
            width = widthSize;
        } else {
            width = desiredWidth() + padH;
            width = Math.max(width, getSuggestedMinimumWidth());
            if (widthMode == MeasureSpec.AT_MOST) width = Math.min(widthSize, width);
        }
        int want = width - padH;
        makeLines(want);

        int height;
        if (heightMode == MeasureSpec.EXACTLY) {
            height = heightSize;
        } else {
            height = textHeight(Math.max(Math.min(mLines.size(), mMaxLines), mMinLines)) + padV;
            height = Math.max(height, getSuggestedMinimumHeight());
            if (heightMode == MeasureSpec.AT_MOST) height = Math.min(height, heightSize);
        }
        setMeasuredDimension(width, height);
    }

    @Override
    protected void onSizeChanged(int w, int h, int oldw, int oldh) {
        mLayoutWidth = -1;
    }

    // --- positions, in the view's coordinates -------------------------------------

    /** How far an editor has scrolled its text to keep the cursor in view. */
    float mTextScrollX;
    float mTextScrollY;

    private int availableWidth() {
        return getWidth() - getPaddingLeft() - getPaddingRight();
    }

    private void layoutLines() {
        final int width = availableWidth();
        if (mLayoutWidth != width) makeLines(width);
    }

    /** The line that `offset` in the text is on. */
    final int lineOfOffset(int offset) {
        layoutLines();
        int line = 0;
        while (line + 1 < mLines.size() && mLineStarts.get(line + 1) <= offset) line++;
        return line;
    }

    final int lineCount() {
        layoutLines();
        return mLines.size();
    }

    final float lineTop(int line) {
        final int innerHeight = getHeight() - getPaddingTop() - getPaddingBottom();
        final int block = textHeight(mLines.size());
        final int gravity = mGravity & Gravity.VERTICAL_GRAVITY_MASK;
        float top = getPaddingTop();
        // Text taller than an editor starts at its top and scrolls.
        if (!isEditor() || block < innerHeight) {
            if (gravity == Gravity.BOTTOM) {
                top += innerHeight - block;
            } else if (gravity == Gravity.CENTER_VERTICAL) {
                top += (innerHeight - block) / 2f;
            }
        }
        return top + line * getLineHeight() - mTextScrollY;
    }

    private float lineLeft(String line) {
        final int gravity = Gravity.getAbsoluteGravity(mGravity, getLayoutDirection())
                & Gravity.HORIZONTAL_GRAVITY_MASK;
        float x = getPaddingLeft();
        if (gravity != Gravity.LEFT) {
            final float space = availableWidth() - mTextPaint.measureText(line);
            if (!isEditor() || space > 0) {
                if (gravity == Gravity.CENTER_HORIZONTAL) {
                    x += space / 2f;
                } else if (gravity == Gravity.RIGHT) {
                    x += space;
                }
            }
        }
        return x - mTextScrollX;
    }

    /** The x position in front of the character at `offset`, which is on `line`. */
    final float xOfOffset(int line, int offset) {
        layoutLines();
        final String text = mText.length() == 0 ? "" : mLines.get(line);
        final int column = Math.max(0, Math.min(offset - mLineStarts.get(line), text.length()));
        return lineLeft(text) + mTextPaint.measureText(text, 0, column);
    }

    /** The first offset on `line`. */
    final int lineStart(int line) {
        layoutLines();
        return mText.length() == 0 ? 0 : Math.min(mLineStarts.get(line), length());
    }

    /**
     * The last offset on `line`: behind its text. Where a line breaks inside of a word that is the start of the next
     * line, so that it is the last character's there, as on Android.
     */
    final int lineEnd(int line) {
        layoutLines();
        if (mText.length() == 0) return 0;
        final String text = mLines.get(line);
        final int start = mLineStarts.get(line);
        int end = start + text.length();
        if (line + 1 < mLines.size() && mLineStarts.get(line + 1) == end && text.length() > 1) {
            end--;
            if (end > start + 1 && Character.isLowSurrogate(text.charAt(end - start))) end--;
        }
        return Math.min(end, length());
    }

    /** The offset in `line` whose position is nearest to `x`. */
    final int offsetInLine(int line, float x) {
        layoutLines();
        if (mText.length() == 0) return 0;
        final String text = mLines.get(line);
        final float left = lineLeft(text);
        int best = 0;
        float distance = Float.MAX_VALUE;
        for (int i = 0, last = lineEnd(line) - mLineStarts.get(line); i <= last; i++) {
            if (i > 0 && i < text.length() && Character.isLowSurrogate(text.charAt(i))) continue;
            final float d = Math.abs(left + mTextPaint.measureText(text, 0, i) - x);
            if (d < distance) {
                distance = d;
                best = i;
            }
        }
        return Math.min(mLineStarts.get(line) + best, length());
    }

    public int getOffsetForPosition(float x, float y) {
        layoutLines();
        final int line = (int) Math.floor((y - lineTop(0)) / Math.max(1, getLineHeight()));
        return offsetInLine(Math.max(0, Math.min(line, mLines.size() - 1)), x);
    }

    // --- drawing ------------------------------------------------------------------

    private final Paint mSelectionPaint = new Paint();

    @Override
    public boolean hasOverlappingRendering() {
        return (getBackground() != null && getBackground().getCurrent() != null) || hasSelection();
    }

    @Override
    protected void onDraw(Canvas canvas) {
        layoutLines();
        if (mLines.isEmpty()) return;
        final boolean editor = isEditor();
        if (editor) {
            canvas.save();
            canvas.clipRect(getPaddingLeft(), getPaddingTop(), getWidth() - getPaddingRight(),
                    getHeight() - getPaddingBottom());
            if (hasSelection() && isFocused()) drawSelection(canvas);
        }
        mTextPaint.setColor(mText.length() == 0 ? mHintColor : mTextColor);
        float baseline = lineTop(0) - mTextPaint.getFontMetrics().top;
        final int lineHeight = getLineHeight();
        // Only the lines in view. Glyphs can be taller than a line: accents on accents, fonts of other scripts.
        final Rect seen = mDrawAllLines ? null : canvas.getClipBounds();
        final float reach = 4 * mTextPaint.getTextSize();
        for (String line : mLines) {
            if (seen == null || baseline + reach >= seen.top && baseline - reach <= seen.bottom) {
                canvas.drawText(line, lineLeft(line), baseline, mTextPaint);
            }
            baseline += lineHeight;
        }
        if (editor) canvas.restore();
    }

    private void drawSelection(Canvas canvas) {
        final int start = Math.min(getSelectionStart(), getSelectionEnd());
        final int end = Math.max(getSelectionStart(), getSelectionEnd());
        mSelectionPaint.setColor(mHighlightColor);
        for (int line = lineOfOffset(start), last = lineOfOffset(end); line <= last; line++) {
            final float top = lineTop(line);
            canvas.drawRect(xOfOffset(line, start), top, xOfOffset(line, end), top + getLineHeight(), mSelectionPaint);
        }
    }

    /** ViewTreeObserver.OnPreDrawListener, for a subclass that calls it: false would stop the drawing. */
    public boolean onPreDraw() {
        return true;
    }

    @Override
    public String toString() {
        return super.toString() + " text=\"" + mText + "\"";
    }
}
