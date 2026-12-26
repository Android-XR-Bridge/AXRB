package axrb.test.views;

import android.content.Context;
import android.graphics.Bitmap;
import android.graphics.Canvas;
import android.graphics.Paint;
import android.graphics.Point;
import android.graphics.Rect;
import android.view.View;
import android.view.ViewGroup;
import android.widget.FrameLayout;
import android.widget.ScrollView;

/** What of a view shows that sticks out of its parents, and what those say is visible. */
final class ClippedChildren {
    private static final int SIZE = 60, COLOR = 0xff30a060;

    private final Context mContext;
    private final StringBuilder mFaults = new StringBuilder();

    private ClippedChildren(Context context) {
        mContext = context;
    }

    static String check(Context context) {
        final ClippedChildren checks = new ClippedChildren(context);
        checks.oneLevel();
        checks.twoLevels();
        checks.padding();
        checks.clipBounds();
        checks.scrolled();
        checks.reactNative();
        checks.pager();
        return checks.mFaults.length() == 0 ? "ok" : checks.mFaults.toString();
    }

    private void oneLevel() {
        final FrameLayout root = root(), parent = group(root, 10, 10, 30, 30);
        final View child = child(parent, 10, 10, 40, 40);
        shows("a root that clips", root, child, 20, 20, 30, 30);
        root.setClipChildren(false);
        shows("a root that does not", root, child, 20, 20, 50, 50);
        parent.setClipChildren(false);
        shows("nor does the parent", root, child, 20, 20, 50, 50);
        child.setTranslationX(-15);
        shows("moved to the other side", root, child, 5, 20, 35, 50);
        child.setTranslationX(0);
        same("clipToPadding", true, parent.getClipToPadding());

        parent.removeView(child);
        final View wide = new View(mContext) {
            private final Paint mPaint = new Paint();

            @Override
            protected void onDraw(Canvas canvas) {
                mPaint.setColor(COLOR);
                canvas.drawRect(-15, -5, getWidth() + 15, getHeight() + 5, mPaint);
            }
        };
        place(parent, wide, 5, 5, 15, 15);
        same("what a view draws outside of itself", new Rect(0, 10, 40, 30), painted(root));
        parent.setClipChildren(true);
        same("and with a parent that clips", new Rect(15, 15, 25, 25), painted(root));
    }

    private void twoLevels() {
        final FrameLayout root = root(), upper = group(root, 5, 5, 45, 40), parent = group(upper, 5, 5, 25, 25);
        final View child = child(parent, 10, 10, 45, 45);
        root.setClipChildren(false);
        shows("cut by the parent of its parent", root, child, 20, 20, 30, 30);
        upper.setClipChildren(false);
        shows("cut by none", root, child, 20, 20, 55, 55);
        root.setClipChildren(true);
        shows("cut by the root", root, child, 20, 20, 45, 40);
    }

    private void padding() {
        final FrameLayout root = root(), parent = group(root, 10, 10, 40, 40);
        final View child = child(parent, -5, -5, 45, 45);
        root.setClipChildren(false);
        parent.setClipChildren(false);
        parent.setPadding(2, 3, 4, 5);
        shows("padding", root, child, 12, 13, 36, 35);
        parent.setPadding(0, 0, 0, 1);
        shows("padding at one side", root, child, 10, 10, 40, 39);
        parent.setClipToPadding(false);
        shows("padding that does not clip", root, child, 5, 5, 55, 55);
        parent.setClipToPadding(true);
        parent.setPadding(0, 0, 0, 0);
        shows("no padding any more", root, child, 5, 5, 55, 55);
    }

    private void clipBounds() {
        final FrameLayout root = root(), parent = group(root, 10, 10, 40, 40);
        final View child = child(parent, 0, 0, 30, 30);
        parent.setClipBounds(new Rect(5, 6, 20, 22));
        shows("clip bounds of the parent", root, child, 15, 16, 30, 32);
        parent.setClipChildren(false);
        root.setClipChildren(false);
        shows("clip bounds though nobody clips children", root, child, 15, 16, 30, 32);
        parent.scrollTo(4, 0);
        child.layout(0, 0, 21, 30);
        shows("clip bounds of a scrolled parent", root, child, 15, 16, 27, 32);
        parent.scrollTo(0, 0);
        parent.setClipBounds(new Rect(21, 0, 30, 30));
        same("a child beside the clip bounds", false, child.getGlobalVisibleRect(new Rect()));
        parent.setClipBounds(null);
        shows("no clip bounds any more", root, child, 10, 10, 31, 40);
    }

    private void scrolled() {
        final FrameLayout root = root(), parent = group(root, 10, 10, 40, 40);
        final View child = child(parent, 0, 0, 50, 45);
        root.setClipChildren(false);
        parent.scrollTo(8, 6);
        shows("a scrolled parent", root, child, 2, 4, 52, 49);
        parent.setPadding(2, 3, 4, 5);
        shows("with padding", root, child, 12, 13, 36, 35);

        final FrameLayout screen = root();
        final ScrollView scroll = new ScrollView(mContext);
        place(screen, scroll, 10, 10, 40, 30);
        final View content = child(scroll, 0, 0, 30, 50);
        scroll.scrollTo(0, 5);
        shows("a ScrollView", screen, content, 10, 10, 40, 30);
        screen.setClipChildren(false);
        shows("a ScrollView whose parent does not clip", screen, content, 10, 5, 40, 55);
    }

    /** Its views never clip their children; those with overflow "hidden" clip the canvas themselves. */
    private void reactNative() {
        final boolean[] hidden = {false};
        final class Plain extends FrameLayout {
            Plain() {
                super(mContext);
                setClipChildren(false);
            }

            @Override
            protected void dispatchDraw(Canvas canvas) {
                if (hidden[0]) canvas.clipRect(0, 0, getWidth(), getHeight());
                super.dispatchDraw(canvas);
            }
        }
        final FrameLayout root = root(), upper = new Plain(), parent = new Plain();
        root.setClipChildren(false);
        place(root, upper, 10, 10, 40, 40);
        place(upper, parent, 5, 5, 25, 25);
        child(parent, -10, 5, 30, 35);
        same("overflow: visible", new Rect(5, 20, 45, 50), painted(root));
        hidden[0] = true;
        same("overflow: hidden", new Rect(15, 20, 35, 35), painted(root));

        final FrameLayout screen = new Plain();
        hidden[0] = false;
        screen.layout(0, 0, SIZE, SIZE);
        final ScrollView scroll = new ScrollView(mContext) {
            @Override
            public void draw(Canvas canvas) {
                final Rect visible = new Rect();
                getDrawingRect(visible);
                canvas.clipRect(visible);
                super.draw(canvas);
            }
        };
        place(screen, scroll, 10, 10, 40, 30);
        child(scroll, 0, 0, 30, 50);
        scroll.scrollTo(0, 5);
        same("a scroll view that clips itself", new Rect(10, 10, 40, 30), painted(screen));
    }

    /** The pages beside the current one peek in where neither the pager nor its parent clips. */
    private void pager() {
        final FrameLayout root = root(), pager = group(root, 20, 10, 40, 30);
        for (int i = 0; i < 5; i++) child(pager, 20 * i, 0, 20 * i + 20, 20);
        pager.scrollTo(40, 0);
        same("a pager that clips", new Rect(20, 10, 40, 30), painted(root));
        root.setClipChildren(false);
        same("a pager with pages that peek in", new Rect(0, 10, SIZE, 30), painted(root));
        pager.setPadding(5, 0, 5, 0);
        same("a pager with padding", new Rect(25, 10, 35, 30), painted(root));
        pager.setClipToPadding(false);
        same("and pages in it", new Rect(0, 10, SIZE, 30), painted(root));
    }

    private FrameLayout root() {
        final FrameLayout root = new FrameLayout(mContext);
        root.layout(0, 0, SIZE, SIZE);
        return root;
    }

    private FrameLayout group(ViewGroup parent, int left, int top, int right, int bottom) {
        return place(parent, new FrameLayout(mContext), left, top, right, bottom);
    }

    private View child(ViewGroup parent, int left, int top, int right, int bottom) {
        final View child = place(parent, new View(mContext), left, top, right, bottom);
        child.setBackgroundColor(COLOR);
        return child;
    }

    private static <T extends View> T place(ViewGroup parent, T view, int left, int top, int right, int bottom) {
        parent.addView(view);
        view.layout(left, top, right, bottom);
        return view;
    }

    /** The child is painted there and nowhere else, and that is what it says itself. */
    private void shows(String what, View root, View child, int left, int top, int right, int bottom) {
        final Rect expected = new Rect(left, top, right, bottom), visible = new Rect(), local = new Rect();
        same(what, expected, painted(root));
        final Point offset = new Point();
        same(what + ", visible", true, child.getGlobalVisibleRect(visible, offset));
        same(what + ", visible part", expected, visible);
        child.getLocalVisibleRect(local);
        local.offset(offset.x, offset.y);
        same(what + ", local part", expected, local);
    }

    /** The rectangle that is painted, or null if it has holes. */
    private static Rect painted(View root) {
        final Bitmap bitmap = Bitmap.createBitmap(SIZE, SIZE, Bitmap.Config.ARGB_8888);
        root.draw(new Canvas(bitmap));
        final Rect all = new Rect();
        int count = 0;
        for (int y = 0; y < SIZE; y++) {
            for (int x = 0; x < SIZE; x++) {
                if (bitmap.getPixel(x, y) != COLOR) continue;
                all.union(new Rect(x, y, x + 1, y + 1));
                count++;
            }
        }
        return count == all.width() * all.height() ? all : null;
    }

    private void same(String what, Object expected, Object got) {
        if (!expected.equals(got)) mFaults.append(what).append(": ").append(got).append(" instead of ").append(expected).append("; ");
    }
}
