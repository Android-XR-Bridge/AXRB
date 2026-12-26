package axrb.test.platform;

import static axrb.test.platform.MainActivity.same;

import android.content.Context;
import android.widget.OverScroller;
import android.widget.Scroller;

/** Scroller and OverScroller, with the numbers of Android at 160 dpi. */
final class Scrolls {
    /** Where a fling of 600 px/s is, every 50 ms. */
    private static final int[] FLING = {0, 28, 48, 62, 70, 75, 78, 80, 80};
    /** Where a scroll over 1000 px in 200 ms is, every 10 ms. */
    private static final int[] SCROLL = {0, 70, 249, 483, 653, 768, 845, 896, 930, 954, 969, 979, 986, 991, 994, 996, 998, 999, 999, 1000, 1000};

    private Scrolls() {}

    static void run(Context context) throws Exception {
        same(context.getResources().getDisplayMetrics().density, 1f);
        ends(context);
        ways(context);
        edges(context);
        changes(context);
    }

    private static void ends(Context context) {
        final int[][] flings = {{0, 0, 0}, {50, 1, 3}, {1000, 194, 647}, {3000, 1308, 4360}, {-8000, -7186, -23942}};
        for (int[] f : flings) {
            final OverScroller over = new OverScroller(context);
            same(over.isFinished(), true);
            same(over.computeScrollOffset(), false);
            over.fling(0, 0, f[0], 2 * f[0], -100000, 100000, -100000, 100000);
            same(over.isFinished(), false);
            same(over.getFinalX(), f[1]);
            same(over.getFinalY(), f[2]);
            over.abortAnimation();
            same(over.isFinished(), true);
            same(over.getCurrY(), f[2]);
        }
        final Scroller scroller = new Scroller(context);
        same(scroller.isFinished(), true);
        scroller.fling(100, 0, 0, 600, 0, 50, 0, 10000);
        same(scroller.getDuration(), 381);
        same(scroller.getFinalX(), 50);
        same(scroller.getFinalY(), 80);
    }

    /** Between the table's values for the time before and after the question; the curve is not as straight as the table, by up to 1.6 %. */
    private static void between(int got, int[] table, int step, int before, int after) {
        final float slack = table[table.length - 1] * 0.02f + 1;
        if (got < at(table, step, before) - slack || got > at(table, step, after) + slack)
            throw new AssertionError(got + " after " + before + " to " + after + " ms");
    }

    private static float at(int[] table, int step, int time) {
        final int i = Math.min(time / step, table.length - 2);
        return table[i] + (table[i + 1] - table[i]) * Math.min(1, (time - i * step) / (float) step);
    }

    private static void ways(Context context) throws Exception {
        final Scroller fling = new Scroller(context), scroll = new Scroller(context);
        fling.fling(0, 0, 0, 600, 0, 0, 0, 10000);
        scroll.startScroll(0, 0, 1000, -500, 200);
        final OverScroller over = new OverScroller(context);
        over.startScroll(10, 0, 0, 1000, 200);
        while (!fling.isFinished() || !scroll.isFinished() || !over.isFinished()) {
            int before = fling.timePassed();
            if (fling.computeScrollOffset()) between(fling.getCurrY(), FLING, 50, before, fling.timePassed());
            before = scroll.timePassed();
            if (scroll.computeScrollOffset()) between(scroll.getCurrX(), SCROLL, 10, before, scroll.timePassed());
            same(Math.abs(scroll.getCurrX() + 2 * scroll.getCurrY()) <= 1, true);
            over.computeScrollOffset();
            Thread.sleep(5);
        }
        same(fling.getCurrY(), 80);
        same(fling.computeScrollOffset(), false);
        same(scroll.getCurrX(), 1000);
        same(scroll.getCurrY(), -500);
        same(over.getCurrX(), 10);
        same(over.getCurrY(), 1000);
    }

    /** A fling that goes 40 px over the edge at 300 and comes back, and a way back from outside. */
    private static void edges(Context context) throws Exception {
        final OverScroller fling = new OverScroller(context), back = new OverScroller(context);
        fling.fling(0, 200, 0, 1500, 0, 0, 0, 300, 0, 40);
        same(fling.getFinalY(), 300);
        same(back.springBack(50, 100, 0, 100, 0, 400), false);
        same(back.springBack(-60, 500, 0, 100, 0, 400), true);
        same(back.getFinalX(), 0);
        same(back.getFinalY(), 400);
        final long start = System.nanoTime();
        int furthest = 0;
        boolean looked = false;
        while (fling.computeScrollOffset()) {
            final long time = (System.nanoTime() - start) / 1000000;
            looked |= time > 100 && time < 250;
            furthest = Math.max(furthest, fling.getCurrY());
            if (fling.getCurrY() > 300) same(fling.isOverScrolled(), true);
            back.computeScrollOffset();
            same(back.getCurrX() >= -60 && back.getCurrX() <= 0 && back.getCurrY() <= 500 && back.getCurrY() >= 400, true);
            Thread.sleep(5);
        }
        if (looked) same(furthest > 320 && furthest <= 340, true);
        same(fling.getCurrY(), 300);
        same(fling.isOverScrolled(), false);
        Thread.sleep(100);
        back.computeScrollOffset();
        back.computeScrollOffset();
        same(back.isFinished(), true);
        same(back.getCurrX(), 0);
        same(back.getCurrY(), 400);
    }

    private static void changes(Context context) throws Exception {
        final Scroller scroller = new Scroller(context);
        scroller.startScroll(0, 0, 100, 100, 10);
        scroller.extendDuration(60000);
        Thread.sleep(20);
        same(scroller.computeScrollOffset(), true);
        same(scroller.isFinished(), false);
        scroller.setFinalX(500);
        same(scroller.getFinalX(), 500);
        scroller.abortAnimation();
        same(scroller.getCurrX(), 500);
        same(scroller.getCurrY(), 100);
        // A second fling in the same direction is faster, the other way it is not.
        final OverScroller over = new OverScroller(context);
        over.fling(0, 0, 0, 3000, 0, 0, -100000, 100000);
        same(over.getCurrVelocity(), 3000f);
        over.fling(0, 0, 0, 3000, 0, 0, -100000, 100000);
        same(over.getCurrVelocity(), 6000f);
        over.fling(0, 0, 0, -3000, 0, 0, -100000, 100000);
        same(over.getCurrVelocity(), 3000f);
        over.forceFinished(true);
        same(over.isFinished(), true);
    }
}
