package android.widget;

import android.content.ClipData;
import android.content.ClipboardManager;
import android.content.Context;
import android.graphics.Canvas;
import android.graphics.Paint;
import android.graphics.Rect;
import android.graphics.drawable.Drawable;
import android.os.SystemClock;
import android.text.Editable;
import android.text.InputFilter;
import android.text.InputType;
import android.text.SpannableStringBuilder;
import android.util.AttributeSet;
import android.view.Gravity;
import android.view.KeyEvent;
import android.view.MotionEvent;
import android.view.View;
import android.view.ViewConfiguration;
import android.view.inputmethod.EditorInfo;
import android.view.inputmethod.InputMethodManager;

/**
 * Text edited with the PC's keyboard (see InputMethodManager), so Enter
 * performs the editor action that a soft keyboard's action button would. Looks like
 * Widget.Material.EditText: 18sp text above a line that is thicker and in the
 * accent colour while focused.
 */
public class EditText extends TextView {
    private static final int BLINK_MILLIS = 500;

    private final Paint mPaint = new Paint();
    private final int mAccent = themeColor(getContext(), android.R.attr.colorAccent, 0xFF009688);
    private final int mLine = themeColor(getContext(), android.R.attr.colorControlNormal, 0x8A000000);
    private long mCursorShown;
    private float mDownX;
    private float mDownY;
    // Set by the superclass constructor through setBackground(), so without an initializer.
    private boolean mOwnBackground;

    private final class Changes implements SpannableStringBuilder.ChangeListener {
        @Override
        public void beforeChange(int start, int before, int after) {
            beforeTextChanged(start, before, after);
        }

        @Override
        public void afterChange(int start, int before, int after) {
            // The selection stays on the same characters.
            updateSelection(moved(getSelectionStart(), start, before, after),
                    moved(getSelectionEnd(), start, before, after));
            textChanged(start, before, after, true);
            final InputMethodManager input = InputMethodManager.peekInstance();
            if (input != null) input.textChanged(EditText.this);
            showCursor();
        }

        private int moved(int offset, int start, int before, int after) {
            if (offset < start) return offset;
            return offset >= start + before ? offset + after - before : start + after;
        }
    }

    public EditText(Context context) {
        this(context, null);
    }

    public EditText(Context context, AttributeSet attrs) {
        this(context, attrs, 0);
    }

    public EditText(Context context, AttributeSet attrs, int defStyleAttr) {
        this(context, attrs, defStyleAttr, 0);
    }

    public EditText(Context context, AttributeSet attrs, int defStyleAttr, int defStyleRes) {
        super(context, attrs, defStyleAttr, defStyleRes);
        final float d = density();
        setFocusable(true);
        setFocusableInTouchMode(true);
        setClickable(true);
        setTextSize(18);
        setTextColor(themeColor(context, android.R.attr.editTextColor, Button.TEXT_PRIMARY));
        setHintTextColor(themeColor(context, android.R.attr.textColorHint, 0x61000000));
        setGravity(Gravity.CENTER_VERTICAL | Gravity.START);
        if (!mOwnBackground) {
            setPadding(Math.round(4 * d), Math.round(10 * d), Math.round(4 * d), Math.round(11 * d));
        }
        setInputType(InputType.TYPE_CLASS_TEXT | InputType.TYPE_TEXT_FLAG_MULTI_LINE);
        setText("", BufferType.EDITABLE);
        readViewAttributes(attrs, defStyleAttr, defStyleRes);
        readTextAttributes(attrs, defStyleAttr, defStyleRes);
    }

    private float density() {
        return getContext().getResources().getDisplayMetrics().density;
    }

    @Override
    boolean isEditor() {
        return true;
    }

    @Override
    public boolean onCheckIsTextEditor() {
        return isEnabled() && getInputType() != InputType.TYPE_NULL;
    }

    // --- text and selection ---------------------------------------------------

    @Override
    public Editable getText() {
        CharSequence t = super.getText();
        if (t instanceof Editable) return (Editable) t;
        setText(t, BufferType.EDITABLE);
        return (Editable) super.getText();
    }

    @Override
    public void setText(CharSequence text, BufferType type) {
        final CharSequence old = super.getText();
        SpannableStringBuilder e = new SpannableStringBuilder(text != null ? text : "");
        final InputFilter[] filters = getFilters();
        if (filters != null) {  // null while the superclass is being constructed
            for (InputFilter f : filters) {
                final CharSequence kept = f.filter(e, 0, e.length(), new SpannableStringBuilder(), 0, 0);
                if (kept != null) e = new SpannableStringBuilder(kept);
            }
            e.setFilters(filters);
        }
        if (old instanceof SpannableStringBuilder) ((SpannableStringBuilder) old).setChangeListener(null);
        super.setText(e, BufferType.EDITABLE);
        if (super.getText() == e) e.setChangeListener(new Changes());  // unless a watcher replaced it
        updateSelection(length(), length());
    }

    @Override
    public void append(CharSequence text, int start, int end) {
        getText().append(text, start, end);
    }

    @Override
    public void setFilters(InputFilter[] filters) {
        super.setFilters(filters);
        CharSequence t = super.getText();
        if (t instanceof Editable) ((Editable) t).setFilters(filters);
    }

    public void setSelection(int start, int stop) {
        if (start < 0 || stop < 0 || start > length() || stop > length()) {
            throw new IndexOutOfBoundsException("setSelection " + start + ", " + stop + " out of length " + length());
        }
        updateSelection(start, stop);
        showCursor();
    }

    public void setSelection(int index) {
        setSelection(index, index);
    }

    public void selectAll() {
        setSelection(0, length());
    }

    public void extendSelection(int index) {
        setSelection(Math.max(getSelectionStart(), 0), index);
    }

    /** Replaces the selection as typing does. */
    private void type(CharSequence text) {
        final int start = Math.max(0, Math.min(getSelectionStart(), getSelectionEnd()));
        final int end = Math.max(0, Math.max(getSelectionStart(), getSelectionEnd()));
        final Editable edited = getText();
        final int rest = edited.length() - end;
        edited.replace(start, end, text);
        // Filters may have kept less than `text`, and a watcher may have changed all of it.
        final int cursor = Math.max(0, Math.min(length() - rest, length()));
        setSelection(cursor);
    }

    // --- keys -----------------------------------------------------------------

    private boolean accepts(int c) {
        final int type = getInputType();
        switch (type & InputType.TYPE_MASK_CLASS) {
            case InputType.TYPE_CLASS_NUMBER:
                return c >= '0' && c <= '9'
                        || c == '-' && (type & InputType.TYPE_NUMBER_FLAG_SIGNED) != 0
                        || c == '.' && (type & InputType.TYPE_NUMBER_FLAG_DECIMAL) != 0;
            case InputType.TYPE_CLASS_PHONE:
                return "0123456789+*#-(). ,/;N".indexOf(c) >= 0;
            case InputType.TYPE_CLASS_DATETIME:
                return "0123456789:-/ apm".indexOf(c) >= 0;
            default:
                return true;
        }
    }

    @Override
    public boolean onKeyDown(int keyCode, KeyEvent event) {
        if (!isEnabled() || getInputType() == InputType.TYPE_NULL) return super.onKeyDown(keyCode, event);
        final boolean shift = event.isShiftPressed();
        // Windows reports AltGr as Ctrl and Alt together; those type characters.
        final boolean control = event.isCtrlPressed() && !event.isAltPressed();
        final int cursor = Math.max(0, getSelectionEnd());
        switch (keyCode) {
            case KeyEvent.KEYCODE_DEL:
                if (!hasSelection()) setSelection(control ? wordStart(cursor) : step(cursor, -1), cursor);
                if (hasSelection()) type("");
                return true;
            case KeyEvent.KEYCODE_FORWARD_DEL:
                if (!hasSelection()) setSelection(cursor, control ? wordEnd(cursor) : step(cursor, 1));
                if (hasSelection()) type("");
                return true;
            case KeyEvent.KEYCODE_DPAD_LEFT:
                if (hasSelection() && !shift) return move(Math.min(getSelectionStart(), cursor), false);
                return move(control ? wordStart(cursor) : step(cursor, -1), shift);
            case KeyEvent.KEYCODE_DPAD_RIGHT:
                if (hasSelection() && !shift) return move(Math.max(getSelectionStart(), cursor), false);
                return move(control ? wordEnd(cursor) : step(cursor, 1), shift);
            case KeyEvent.KEYCODE_DPAD_UP:
            case KeyEvent.KEYCODE_DPAD_DOWN: {
                final int line = lineOfOffset(cursor);
                final int target = line + (keyCode == KeyEvent.KEYCODE_DPAD_UP ? -1 : 1);
                if (target < 0 || target >= lineCount()) return false;  // the focus moves on
                return move(offsetInLine(target, xOfOffset(line, cursor)), shift);
            }
            case KeyEvent.KEYCODE_MOVE_HOME:
                move(control ? 0 : lineStart(lineOfOffset(cursor)), shift);
                return true;
            case KeyEvent.KEYCODE_MOVE_END:
                move(control ? length() : lineEnd(lineOfOffset(cursor)), shift);
                return true;
            case KeyEvent.KEYCODE_PAGE_UP:
            case KeyEvent.KEYCODE_PAGE_DOWN: {
                if (event.isCtrlPressed()) return super.onKeyDown(keyCode, event);
                final boolean up = keyCode == KeyEvent.KEYCODE_PAGE_UP;
                final Rect visible = new Rect();
                final int page = getGlobalVisibleRect(visible) ? visible.height() : 0;
                final int line = lineOfOffset(cursor);
                // As many lines as there are in view, begun ones included. Alt, the first and the last line: to the text's end.
                final int lines = (int) Math.ceil(page / (float) Math.max(1, getLineHeight()));
                final int target = up ? line - lines : line + lines;
                if (event.isAltPressed() || target < 0 || target >= lineCount()) return move(up ? 0 : length(), shift);
                return move(offsetInLine(target, xOfOffset(line, cursor)), shift);
            }
            case KeyEvent.KEYCODE_ENTER:
            case KeyEvent.KEYCODE_NUMPAD_ENTER:
                if (event.getRepeatCount() > 0 && isSingleLine()) return true;
                if (isSingleLine()) {
                    enterAction();
                } else {
                    type("\n");
                }
                return true;
            default:
                break;
        }
        if (control) return shortcut(keyCode) || super.onKeyDown(keyCode, event);
        if (!event.isPrintingKey()) return super.onKeyDown(keyCode, event);
        final int c = event.getUnicodeChar();
        if (accepts(c)) type(new String(Character.toChars(c)));
        return true;
    }

    private boolean shortcut(int keyCode) {
        final ClipboardManager clipboard = getContext().getSystemService(ClipboardManager.class);
        final int start = Math.min(getSelectionStart(), getSelectionEnd());
        final int end = Math.max(getSelectionStart(), getSelectionEnd());
        switch (keyCode) {
            case KeyEvent.KEYCODE_A:
                selectAll();
                return true;
            case KeyEvent.KEYCODE_X:
            case KeyEvent.KEYCODE_C:
                if (start < end) {
                    clipboard.setPrimaryClip(ClipData.newPlainText(null, getText().subSequence(start, end)));
                    if (keyCode == KeyEvent.KEYCODE_X) type("");
                }
                return true;
            case KeyEvent.KEYCODE_V: {
                final ClipData clip = clipboard.getPrimaryClip();
                if (clip != null && clip.getItemCount() > 0) {
                    type(clip.getItemAt(0).coerceToText(getContext()).toString());
                }
                return true;
            }
            default:
                return false;
        }
    }

    /** What the action button of a soft keyboard does. */
    private void enterAction() {
        int action = getImeOptions() & 0xff;
        final View next = focusSearch(View.FOCUS_DOWN);
        if (action == EditorInfo.IME_ACTION_UNSPECIFIED) {
            action = next instanceof EditText ? EditorInfo.IME_ACTION_NEXT : EditorInfo.IME_ACTION_DONE;
        }
        if (action == EditorInfo.IME_ACTION_NONE) return;
        onEditorAction(action);
        if (action == EditorInfo.IME_ACTION_NEXT && isFocused() && next != null) next.requestFocus();
    }

    /** Moves the cursor; false if it is there already, so that the key can move the focus. */
    private boolean move(int offset, boolean select) {
        final int start = select ? Math.max(0, getSelectionStart()) : offset;
        if (start == getSelectionStart() && offset == getSelectionEnd()) return false;
        setSelection(start, offset);
        return true;
    }

    private int step(int offset, int by) {
        final CharSequence t = getText();
        final int next = offset + by;
        if (next <= 0) return 0;
        if (next >= t.length()) return t.length();
        return Character.isLowSurrogate(t.charAt(next)) ? next + by : next;
    }

    private int wordStart(int offset) {
        final CharSequence t = getText();
        while (offset > 0 && !Character.isLetterOrDigit(t.charAt(offset - 1))) offset--;
        while (offset > 0 && Character.isLetterOrDigit(t.charAt(offset - 1))) offset--;
        return offset;
    }

    private int wordEnd(int offset) {
        final CharSequence t = getText();
        while (offset < t.length() && !Character.isLetterOrDigit(t.charAt(offset))) offset++;
        while (offset < t.length() && Character.isLetterOrDigit(t.charAt(offset))) offset++;
        return offset;
    }

    // --- touch, focus and drawing ---------------------------------------------

    @Override
    public boolean onTouchEvent(MotionEvent event) {
        final int action = event.getActionMasked();
        if (action == MotionEvent.ACTION_DOWN) {
            mDownX = event.getX();
            mDownY = event.getY();
        }
        final boolean handled = super.onTouchEvent(event);
        final int slop = ViewConfiguration.get(getContext()).getScaledTouchSlop();
        if (action == MotionEvent.ACTION_UP && isFocused() && Math.abs(event.getX() - mDownX) <= slop
                && Math.abs(event.getY() - mDownY) <= slop) {
            setSelection(getOffsetForPosition(event.getX(), event.getY()));
        }
        return handled;
    }

    @Override
    protected void onFocusChanged(boolean gainFocus, int direction, Rect previouslyFocusedRect) {
        super.onFocusChanged(gainFocus, direction, previouslyFocusedRect);
        if (gainFocus && getSelectionEnd() < 0) updateSelection(length(), length());
        showCursor();
    }

    @Override
    public void onWindowFocusChanged(boolean hasWindowFocus) {
        super.onWindowFocusChanged(hasWindowFocus);
        showCursor();
    }

    @Override
    public void setBackground(Drawable background) {
        mOwnBackground = true;
        super.setBackground(background);
    }

    /** Starts a new blink with the cursor visible, scrolled into view. */
    private void showCursor() {
        mCursorShown = SystemClock.uptimeMillis();
        if (getWidth() > 0) {
            final int cursor = Math.max(0, getSelectionEnd());
            final int line = lineOfOffset(cursor);
            final float width = 2 * density();
            final float x = xOfOffset(line, cursor);
            final float left = getPaddingLeft(), right = getWidth() - getPaddingRight() - width;
            if (x > right) mTextScrollX += x - right;
            if (x < left) mTextScrollX = Math.max(0, mTextScrollX - (left - x));
            final float top = getPaddingTop(), bottom = getHeight() - getPaddingBottom();
            final float y = lineTop(line);
            if (y + getLineHeight() > bottom && line > 0) mTextScrollY += y + getLineHeight() - bottom;
            if (y < top) mTextScrollY = Math.max(0, mTextScrollY - (top - y));
        }
        invalidate();
    }

    @Override
    protected void onSizeChanged(int w, int h, int oldw, int oldh) {
        super.onSizeChanged(w, h, oldw, oldh);
        mTextScrollX = 0;
        mTextScrollY = 0;
        showCursor();
    }

    @Override
    protected void onDraw(Canvas canvas) {
        final float d = density();
        if (!mOwnBackground) {
            mPaint.setColor(isFocused() ? mAccent : mLine);
            final float bottom = getHeight() - 7 * d;
            canvas.drawRect(4 * d, bottom - (isFocused() ? 2 : 1) * d, getWidth() - 4 * d, bottom, mPaint);
        }
        super.onDraw(canvas);
        if (!isFocused() || !hasWindowFocus() || !isCursorVisible() || !isEnabled()) return;
        final long since = SystemClock.uptimeMillis() - mCursorShown;
        if (since / BLINK_MILLIS % 2 == 0 && !hasSelection()) {
            final int cursor = Math.max(0, getSelectionEnd());
            final int line = lineOfOffset(cursor);
            final float x = xOfOffset(line, cursor), y = lineTop(line);
            mPaint.setColor(mAccent);
            canvas.drawRect(x, y, x + 2 * d, y + getLineHeight(), mPaint);
        }
        postInvalidateDelayed(BLINK_MILLIS - since % BLINK_MILLIS);
    }
}
