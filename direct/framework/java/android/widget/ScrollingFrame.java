package android.widget;

import android.content.Context;
import android.util.AttributeSet;
import android.view.FocusFinder;
import android.view.KeyEvent;
import android.view.MotionEvent;
import android.view.VelocityTracker;
import android.view.View;
import android.view.ViewConfiguration;
import android.view.ViewGroup;

/**
 * What ScrollView and HorizontalScrollView share: one child, larger than the
 * view along one axis, moved by dragging, flinging, the wheel and keys.
 *
 * Runtime-internal (hidden on Android).
 */
class ScrollingFrame extends FrameLayout {
    /** A fling's speed falls to 1/e in this time. */
    private static final float FLING_DECAY_SECONDS = 0.33f;

    private final boolean mVertical;
    private final int mTouchSlop;
    private final int mMinimumVelocity;
    private final int mMaximumVelocity;
    private VelocityTracker mVelocity;
    private boolean mDragging;
    private float mLast;
    private boolean mFillViewport;
    private final Glide mGlide = new Glide();

    /** Moves the content on the frame clock: a fling, or a way to a target. */
    private final class Glide implements Runnable {
        private float mSpeed;      // px/s of a fling, 0 when moving to mTarget
        private float mPosition;
        private int mTarget;
        private long mTime;
        private boolean mActive;

        void fling(float speed) {
            start();
            mSpeed = speed;
        }

        void to(int target) {
            start();
            mSpeed = 0;
            mTarget = Math.max(0, Math.min(limit(), target));
        }

        private void start() {
            mPosition = position();
            mTime = System.nanoTime();
            if (!mActive) postOnAnimation(this);
            mActive = true;
        }

        void stop() {
            if (mActive) removeCallbacks(this);
            mActive = false;
        }

        public void run() {
            final long now = System.nanoTime();
            final float dt = Math.min(0.1f, (now - mTime) / 1e9f);
            mTime = now;
            final float keep = (float) Math.exp(-dt / FLING_DECAY_SECONDS);
            boolean more;
            if (mSpeed != 0) {
                mPosition += mSpeed * FLING_DECAY_SECONDS * (1 - keep);
                mSpeed *= keep;
                more = Math.abs(mSpeed) > mMinimumVelocity / 2f && mPosition > 0 && mPosition < limit();
            } else {
                // Four times as fast as a fling fades.
                mPosition = mTarget + (mPosition - mTarget) * keep * keep * keep * keep;
                more = Math.abs(mTarget - mPosition) >= 1;
                if (!more) mPosition = mTarget;
            }
            moveTo(Math.round(mPosition));
            mActive = more;
            if (more) postOnAnimation(this);
        }
    }

    ScrollingFrame(Context context, AttributeSet attrs, int defStyleAttr, int defStyleRes, boolean vertical) {
        super(context, attrs, defStyleAttr, defStyleRes);
        mVertical = vertical;
        final ViewConfiguration configuration = ViewConfiguration.get(context);
        mTouchSlop = configuration.getScaledTouchSlop();
        mMinimumVelocity = configuration.getScaledMinimumFlingVelocity();
        mMaximumVelocity = configuration.getScaledMaximumFlingVelocity();
        setFocusable(true);
        setDescendantFocusability(FOCUS_AFTER_DESCENDANTS);
        setWillNotDraw(false);
    }

    public boolean isFillViewport() {
        return mFillViewport;
    }

    public void setFillViewport(boolean fillViewport) {
        if (mFillViewport == fillViewport) return;
        mFillViewport = fillViewport;
        requestLayout();
    }

    // --- one child ---------------------------------------------------------------------------

    @Override
    public void addView(View child, int index, ViewGroup.LayoutParams params) {
        if (getChildCount() > 0) throw new IllegalStateException(getClass().getSimpleName() + " can host only one direct child");
        super.addView(child, index, params);
    }

    @Override
    protected void measureChildWithMargins(View child, int parentWidthSpec, int widthUsed, int parentHeightSpec,
            int heightUsed) {
        final MarginLayoutParams lp = (MarginLayoutParams) child.getLayoutParams();
        final int horizontal = getPaddingLeft() + getPaddingRight() + lp.leftMargin + lp.rightMargin;
        final int vertical = getPaddingTop() + getPaddingBottom() + lp.topMargin + lp.bottomMargin;
        if (mVertical) {
            child.measure(getChildMeasureSpec(parentWidthSpec, horizontal + widthUsed, lp.width),
                    alongSpec(parentHeightSpec, lp.height));
        } else {
            child.measure(alongSpec(parentWidthSpec, lp.width),
                    getChildMeasureSpec(parentHeightSpec, vertical + heightUsed, lp.height));
        }
    }

    /** As long as it wants to be along the scrolling axis. */
    private static int alongSpec(int parentSpec, int wanted) {
        return wanted >= 0 ? MeasureSpec.makeMeasureSpec(wanted, MeasureSpec.EXACTLY)
                : MeasureSpec.makeMeasureSpec(MeasureSpec.getSize(parentSpec), MeasureSpec.UNSPECIFIED);
    }

    @Override
    protected void onMeasure(int widthMeasureSpec, int heightMeasureSpec) {
        super.onMeasure(widthMeasureSpec, heightMeasureSpec);
        if (!mFillViewport || getChildCount() == 0) return;
        final View child = getChildAt(0);
        final MarginLayoutParams lp = (MarginLayoutParams) child.getLayoutParams();
        final int width = getMeasuredWidth() - getPaddingLeft() - getPaddingRight() - lp.leftMargin - lp.rightMargin;
        final int height = getMeasuredHeight() - getPaddingTop() - getPaddingBottom() - lp.topMargin - lp.bottomMargin;
        if (mVertical ? child.getMeasuredHeight() >= height : child.getMeasuredWidth() >= width) return;
        child.measure(mVertical ? getChildMeasureSpec(widthMeasureSpec, getMeasuredWidth() - width, lp.width)
                        : MeasureSpec.makeMeasureSpec(width, MeasureSpec.EXACTLY),
                mVertical ? MeasureSpec.makeMeasureSpec(height, MeasureSpec.EXACTLY)
                        : getChildMeasureSpec(heightMeasureSpec, getMeasuredHeight() - height, lp.height));
    }

    @Override
    protected void onLayout(boolean changed, int l, int t, int r, int b) {
        super.onLayout(changed, l, t, r, b);
        moveTo(position());  // within the new limits
    }

    // --- position -----------------------------------------------------------------------------

    private int position() {
        return mVertical ? getScrollY() : getScrollX();
    }

    private int limit() {
        if (getChildCount() == 0) return 0;
        final View child = getChildAt(0);
        final MarginLayoutParams lp = (MarginLayoutParams) child.getLayoutParams();
        return Math.max(0, mVertical
                ? child.getHeight() + lp.topMargin + lp.bottomMargin - (getHeight() - getPaddingTop() - getPaddingBottom())
                : child.getWidth() + lp.leftMargin + lp.rightMargin - (getWidth() - getPaddingLeft() - getPaddingRight()));
    }

    /** Whether the content moved. */
    private boolean moveTo(int position) {
        position = Math.max(0, Math.min(limit(), position));
        if (position == position()) return false;
        if (mVertical) super.scrollTo(getScrollX(), position);
        else super.scrollTo(position, getScrollY());
        return true;
    }

    @Override
    public void scrollTo(int x, int y) {
        mGlide.stop();
        moveTo(mVertical ? y : x);
    }

    public final void smoothScrollTo(int x, int y) {
        mGlide.to(mVertical ? y : x);
    }

    public final void smoothScrollBy(int dx, int dy) {
        mGlide.to(position() + (mVertical ? dy : dx));
    }

    public void fling(int velocity) {
        mGlide.fling(velocity);
    }

    /** FOCUS_UP/LEFT: the start, FOCUS_DOWN/RIGHT: the end. */
    public boolean fullScroll(int direction) {
        final boolean end = direction == FOCUS_DOWN || direction == FOCUS_RIGHT;
        final int target = end ? limit() : 0;
        if (target == position()) return false;
        mGlide.to(target);
        return true;
    }

    public boolean pageScroll(int direction) {
        final int page = mVertical ? getHeight() : getWidth();
        return arrow(direction == FOCUS_DOWN || direction == FOCUS_RIGHT ? page : -page);
    }

    private boolean arrow(int distance) {
        final int target = Math.max(0, Math.min(limit(), position() + distance));
        if (target == position()) return false;
        mGlide.to(target);
        return true;
    }

    @Override
    protected int computeVerticalScrollRange() {
        return mVertical ? limit() + getHeight() : super.computeVerticalScrollRange();
    }

    @Override
    protected int computeHorizontalScrollRange() {
        return mVertical ? super.computeHorizontalScrollRange() : limit() + getWidth();
    }

    @Override
    public boolean requestChildRectangleOnScreen(View child, android.graphics.Rect rectangle, boolean immediate) {
        final int start = (mVertical ? rectangle.top + child.getTop() : rectangle.left + child.getLeft());
        final int length = mVertical ? rectangle.height() : rectangle.width();
        final int size = mVertical ? getHeight() : getWidth();
        int target = position();
        if (start + length > target + size) target = start + length - size;
        if (start < target) target = start;
        target = Math.max(0, Math.min(limit(), target));
        if (target == position()) return false;
        if (immediate) scrollTo(target, target);
        else mGlide.to(target);
        return true;
    }

    @Override
    public void requestChildFocus(View child, View focused) {
        super.requestChildFocus(child, focused);
        if (isLayoutRequested() || focused == null) return;
        final android.graphics.Rect r = new android.graphics.Rect();
        focused.getDrawingRect(r);
        offsetDescendantRectToMyCoords(focused, r);
        r.offset(-getChildAt(0).getLeft(), -getChildAt(0).getTop());
        requestChildRectangleOnScreen(getChildAt(0), r, false);
    }

    // --- input --------------------------------------------------------------------------------

    private float along(MotionEvent e) {
        return mVertical ? e.getY() : e.getX();
    }

    @Override
    public boolean onInterceptTouchEvent(MotionEvent ev) {
        switch (ev.getActionMasked()) {
            case MotionEvent.ACTION_DOWN:
                mLast = along(ev);
                track(ev, true);
                mDragging = mGlide.mActive;  // a touch stops a fling and does not click
                mGlide.stop();
                break;
            case MotionEvent.ACTION_MOVE:
                track(ev, false);
                if (!mDragging && limit() > 0 && Math.abs(along(ev) - mLast) > mTouchSlop) {
                    mDragging = true;
                    mLast = along(ev);
                    if (getParent() != null) getParent().requestDisallowInterceptTouchEvent(true);
                }
                break;
            case MotionEvent.ACTION_UP:
            case MotionEvent.ACTION_CANCEL:
                endDrag();
                break;
        }
        return mDragging;
    }

    @Override
    public boolean onTouchEvent(MotionEvent ev) {
        track(ev, false);
        switch (ev.getActionMasked()) {
            case MotionEvent.ACTION_DOWN:
                if (getChildCount() == 0) return false;
                mLast = along(ev);
                mGlide.stop();
                break;
            case MotionEvent.ACTION_MOVE: {
                final float at = along(ev);
                if (!mDragging) {
                    if (Math.abs(at - mLast) <= mTouchSlop) break;
                    mDragging = true;
                    if (getParent() != null) getParent().requestDisallowInterceptTouchEvent(true);
                }
                final int moved = Math.round(mLast - at);
                if (moved != 0) moveTo(position() + moved);
                mLast -= moved;
                break;
            }
            case MotionEvent.ACTION_UP:
                if (mDragging && mVelocity != null) {
                    mVelocity.computeCurrentVelocity(1000, mMaximumVelocity);
                    final float speed = mVertical ? mVelocity.getYVelocity() : mVelocity.getXVelocity();
                    if (Math.abs(speed) > mMinimumVelocity) fling(Math.round(-speed));
                }
                endDrag();
                break;
            case MotionEvent.ACTION_CANCEL:
                endDrag();
                break;
        }
        return true;
    }

    private void track(MotionEvent ev, boolean fresh) {
        if (mVelocity == null) mVelocity = VelocityTracker.obtain();
        else if (fresh) mVelocity.clear();
        mVelocity.addMovement(ev);
    }

    private void endDrag() {
        mDragging = false;
        if (mVelocity != null) mVelocity.recycle();
        mVelocity = null;
    }

    @Override
    public boolean onGenericMotionEvent(MotionEvent event) {
        if (event.getActionMasked() == MotionEvent.ACTION_SCROLL && !mDragging) {
            final float lines = event.getAxisValue(MotionEvent.AXIS_VSCROLL);
            if (lines != 0) {
                mGlide.stop();
                if (moveTo(position() - Math.round(lines * 64 * getResources().getDisplayMetrics().density))) return true;
            }
        }
        return super.onGenericMotionEvent(event);
    }

    @Override
    public boolean dispatchKeyEvent(KeyEvent event) {
        if (super.dispatchKeyEvent(event)) return true;
        if (event.getAction() != KeyEvent.ACTION_DOWN || limit() == 0) return false;
        switch (event.getKeyCode()) {
            case KeyEvent.KEYCODE_DPAD_UP: return mVertical && focusOrScroll(FOCUS_UP);
            case KeyEvent.KEYCODE_DPAD_DOWN: return mVertical && focusOrScroll(FOCUS_DOWN);
            case KeyEvent.KEYCODE_DPAD_LEFT: return !mVertical && focusOrScroll(FOCUS_LEFT);
            case KeyEvent.KEYCODE_DPAD_RIGHT: return !mVertical && focusOrScroll(FOCUS_RIGHT);
            case KeyEvent.KEYCODE_PAGE_UP: return mVertical && pageScroll(FOCUS_UP);
            case KeyEvent.KEYCODE_PAGE_DOWN: return mVertical && pageScroll(FOCUS_DOWN);
            case KeyEvent.KEYCODE_SPACE: return mVertical && pageScroll(event.isShiftPressed() ? FOCUS_UP : FOCUS_DOWN);
        }
        return false;
    }

    /** To the next focusable view when it is near, else half a page on. */
    private boolean focusOrScroll(int direction) {
        final View focused = findFocus();
        final View next = FocusFinder.getInstance().findNextFocus(this, focused == this ? null : focused, direction);
        final int half = (mVertical ? getHeight() : getWidth()) / 2;
        if (next != null && next != focused) {
            final android.graphics.Rect r = new android.graphics.Rect();
            next.getDrawingRect(r);
            offsetDescendantRectToMyCoords(next, r);
            final int start = (mVertical ? r.top : r.left) - position(), end = (mVertical ? r.bottom : r.right) - position();
            if (end > -half && start < half * 3) return next.requestFocus(direction);
        }
        return arrow(direction == FOCUS_DOWN || direction == FOCUS_RIGHT ? half : -half);
    }

    @Override
    protected void onDetachedFromWindow() {
        mGlide.stop();
        super.onDetachedFromWindow();
    }

    /** A touch may turn into a drag, so children wait before they look pressed. */
    @Override
    public boolean shouldDelayChildPressedState() {
        return true;
    }
}
