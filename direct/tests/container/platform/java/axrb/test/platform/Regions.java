package axrb.test.platform;

import static axrb.test.platform.MainActivity.fails;
import static axrb.test.platform.MainActivity.same;

import android.graphics.Path;
import android.graphics.Rect;
import android.graphics.RectF;
import android.graphics.Region;
import android.graphics.RegionIterator;
import android.os.Parcel;
import java.util.ArrayList;
import java.util.List;
import java.util.Random;

/** Region. The expected rectangles are those of Android 16's own class. */
final class Regions {
    private Regions() {}

    static void run() {
        operations();
        single();
        questions();
        moved();
        pixels();
        paths();
        outlines();
        parcel();
    }

    /** Its rectangles in order. */
    private static String say(Region region) {
        final StringBuilder s = new StringBuilder();
        final Rect r = new Rect();
        for (final RegionIterator i = new RegionIterator(region); i.next(r); ) s.append(s.length() > 0 ? ", " : "").append(say(r));
        return s.toString();
    }

    private static String say(Rect r) {
        return r.left + " " + r.top + " " + r.right + " " + r.bottom;
    }

    private static void operations() {
        final String[] want = {"0 0 10 5, 0 5 5 10", "5 5 10 10", "0 0 10 5, 0 5 15 10, 5 10 15 15", "0 0 10 5, 0 5 5 10, 10 5 15 10, 5 10 15 15", "10 5 15 10, 5 10 15 15", "5 5 15 15"};
        final String[] toNothing = {"0 0 10 10", "", "0 0 10 10", "0 0 10 10", "", ""};
        final Region a = new Region(0, 0, 10, 10), b = new Region(new Rect(5, 5, 15, 15));
        for (final Region.Op op : Region.Op.values()) {
            final String what = op + ": ", all = what + want[op.ordinal()];
            Region r = new Region(1, 1, 2, 2);
            same(r.op(a, b, op), true);
            same(what + say(r), all);
            r = new Region(a);
            same(r.op(b, op), true);
            same(what + say(r), all);
            r = new Region(a);
            same(r.op(5, 5, 15, 15, op), true);
            same(what + say(r), all);
            same(r.op(new Rect(0, 0, 10, 10), b, op), true);
            same(what + say(r), all);
            r = new Region(a);
            same(r.op(new Rect(5, 5, 1, 1), op), !toNothing[op.ordinal()].isEmpty());
            same(what + say(r), what + toNothing[op.ordinal()]);
            r = new Region(b);
            r.op(a, r, op);  // the result is an operand
            same(what + say(r), all);
        }
        same(say(a) + ", " + say(b), "0 0 10 10, 5 5 15 15");
        final Region r = new Region(a);
        same(r.union(new Rect(10, 0, 20, 10)), true);  // side by side: one rectangle
        same(r.isRect() + " " + say(r), "true 0 0 20 10");
        same(r.op(5, 0, 15, 10, Region.Op.DIFFERENCE), true);
        same(r.isRect() + " " + r.isComplex() + " " + say(r), "false true 0 0 5 10, 15 0 20 10");
        same(r.op(r, Region.Op.XOR), false);
        same(r.isEmpty(), true);
    }

    private static void single() {
        final Region r = new Region();
        same(r.isEmpty() + " " + r.isRect() + " " + r.isComplex() + " " + r, "true false false SkRegion()");
        same(r.set(1, 2, 3, 4), true);
        same(r.isEmpty() + " " + r.isRect() + " " + r.isComplex() + " " + r, "false true false SkRegion((1,2,3,4))");
        same(say(r.getBounds()), "1 2 3 4");
        same(r.set(new Rect(5, 5, 1, 9)), false);  // not sorted: nothing
        final Rect bounds = new Rect(7, 7, 7, 7);
        same(r.getBounds(bounds) + " " + say(bounds), "false 0 0 0 0");
        same(r.set(new Region()), true);  // this one says so always
        same(r.set(0, 0, Integer.MAX_VALUE - 1, 5), true);
        same(r.set(0, 0, Integer.MAX_VALUE, 5), false);
        same(r.set(Integer.MIN_VALUE, 0, 0, 5), false);  // too wide for a number
        same(r.equals(new Region()), true);
        same(r.equals(null), false);
        same(new Region(1, 2, 3, 4).equals(new Region(1, 2, 3, 4)), true);
        same(new Region(1, 2, 3, 4).equals(new Region(1, 2, 3, 5)), false);
        fails(NullPointerException.class, () -> r.getBounds(null));

        r.set(0, 0, 9, 9);
        final RegionIterator i = new RegionIterator(r);
        r.setEmpty();
        same(i.next(bounds) + " " + say(bounds) + " " + i.next(bounds) + " " + say(bounds), "true 0 0 9 9 false 0 0 9 9");  // of its own copy
        fails(NullPointerException.class, () -> i.next(null));
    }

    private static Region frame() {
        final Region r = new Region(0, 0, 9, 9);
        r.op(3, 3, 6, 6, Region.Op.DIFFERENCE);
        return r;
    }

    private static void questions() {
        final Region r = frame(), rect = new Region(0, 0, 10, 10), none = new Region();
        same(say(r), "0 0 9 3, 0 3 3 6, 6 3 9 6, 0 6 9 9");
        same(r.contains(3, 3) + " " + r.contains(2, 3) + " " + r.contains(8, 8) + " " + r.contains(9, 8) + " " + r.contains(6, 4) + " " + r.contains(-1, 4), "false true true false true false");
        same(rect.quickContains(0, 0, 10, 10) + " " + rect.quickContains(new Rect(0, 0, 11, 10)) + " " + rect.quickContains(3, 3, 3, 3), "true false false");
        same(r.quickContains(0, 0, 1, 1), false);  // it is not a rectangle, so the answer is not sure
        same(r.quickReject(new Rect(4, 4, 5, 5)) + " " + r.quickReject(9, 0, 12, 5) + " " + r.quickReject(3, 3, 3, 3) + " " + none.quickReject(0, 0, 1, 1), "false true true true");
        same(r.quickReject(new Region(5, 5, 15, 15)) + " " + r.quickReject(new Region(9, 9, 15, 15)) + " " + r.quickReject(none), "false true true");
    }

    private static void moved() {
        final Region r = frame(), to = new Region(1, 1, 2, 2);
        r.translate(3, -4, to);
        same(say(to), "3 -4 12 -1, 3 -1 6 2, 9 -1 12 2, 3 2 12 5");
        same(say(r), "0 0 9 3, 0 3 3 6, 6 3 9 6, 0 6 9 9");
        r.translate(3, -4);
        same(r.equals(to), true);
        new Region().translate(1, 1, to);
        same(to.isEmpty(), true);
        r.translate(Integer.MAX_VALUE, 0);  // no farther than numbers go
        same(r.getBounds().right + " " + r.contains(Integer.MAX_VALUE - 1, 0) + " " + r.contains(Integer.MAX_VALUE - 5, 0), Integer.MAX_VALUE + " true false");
    }

    /** Random operations beside the same ones on a field of pixels. */
    private static void pixels() {
        final int n = 24;
        final Random random = new Random(5);
        boolean[] field = new boolean[n * n];
        final Region region = new Region();
        for (int step = 0; step < 3000; step++) {
            final Region.Op op = Region.Op.values()[random.nextInt(step % 50 == 0 ? 6 : 5)];
            final Region other = new Region();
            final boolean[] others = new boolean[n * n];
            for (int k = random.nextInt(3); k >= 0; k--) {
                final int x = random.nextInt(n), y = random.nextInt(n), right = x + random.nextInt(n - x + 1), bottom = y + random.nextInt(n - y + 1);
                other.op(x, y, right, bottom, Region.Op.UNION);
                for (int i = y; i < bottom; i++) {
                    for (int j = x; j < right; j++) others[i * n + j] = true;
                }
            }
            int left = n, top = n, right = 0, bottom = 0, count = 0;
            final boolean[] now = new boolean[n * n];
            for (int i = 0; i < n * n; i++) {
                final boolean a = field[i], b = others[i];
                now[i] = op == Region.Op.DIFFERENCE ? a && !b : op == Region.Op.INTERSECT ? a && b : op == Region.Op.UNION ? a || b
                        : op == Region.Op.XOR ? a != b : op == Region.Op.REVERSE_DIFFERENCE ? b && !a : b;
                if (!now[i]) continue;
                count++;
                left = Math.min(left, i % n);
                right = Math.max(right, i % n + 1);
                top = Math.min(top, i / n);
                bottom = Math.max(bottom, i / n + 1);
            }
            field = now;
            same(region.op(other, op), count > 0);
            for (int i = 0; i < n * n; i++) {
                if (region.contains(i % n, i / n) != now[i]) throw new AssertionError("step " + step + ", " + op + ": " + i % n + ", " + i / n + " in " + region);
            }
            same(say(region.getBounds()), count == 0 ? "0 0 0 0" : left + " " + top + " " + right + " " + bottom);
            same(region.isRect(), count > 0 && count == (right - left) * (bottom - top));
            same(region.isComplex(), !region.isEmpty() && !region.isRect());
            // From its rectangles in another order it becomes the same.
            final List<Rect> rects = new ArrayList<>();
            Rect r = new Rect();
            for (final RegionIterator i = new RegionIterator(region); i.next(r); r = new Rect()) {
                count -= r.width() * r.height();
                rects.add(random.nextInt(rects.size() + 1), r);
            }
            same(count, 0);
            final Region again = new Region();
            for (final Rect one : rects) again.union(one);
            same(again.equals(region) && region.equals(again) && again.toString().equals(region.toString()), true);
        }
    }

    private static String say(float shift, boolean triangle, Path.FillType type) {
        final Path p = new Path();
        if (triangle) {
            p.moveTo(2 + shift, 2 + shift);
            p.lineTo(6 + shift, 2 + shift);
            p.lineTo(2 + shift, 6 + shift);
        } else {
            p.addRect(2 + shift, 2 + shift, 5 + shift, 5 + shift, Path.Direction.CCW);
        }
        p.setFillType(type);
        final Region r = new Region(1, 1, 2, 2);
        same(r.setPath(p, new Region(0, 0, 7, 7)), !r.isEmpty());
        return say(r);
    }

    private static void paths() {
        final Path.FillType in = Path.FillType.WINDING, out = Path.FillType.INVERSE_WINDING;
        same(say(0, false, in), "2 2 5 5");
        same(say(0.49f, false, in), "2 2 5 5");
        same(say(0.5f, false, in), "3 3 6 6");  // a pixel's middle on the right and lower side counts, on the others it does not
        same(say(0.51f, false, in), "3 3 6 6");
        same(say(0, false, out), "0 0 7 2, 0 2 2 5, 5 2 7 5, 0 5 7 7");
        same(say(0, true, in), "2 2 6 3, 2 3 5 4, 2 4 4 5, 2 5 3 6");
        same(say(0.25f, true, in), "2 2 6 3, 2 3 5 4, 2 4 4 5, 2 5 3 6");

        final Region clip = new Region(0, 0, 100, 100), frame = frame(), r = new Region(1, 1, 2, 2);
        final Path p = new Path();
        same(r.setPath(p, clip) + " " + say(r), "false ");
        p.setFillType(out);  // everything
        same(r.setPath(p, frame) + " " + r.equals(frame), "true true");
        p.setFillType(in);
        p.addRect(2, 2, 7, 7, Path.Direction.CW);
        same(r.setPath(p, frame), true);
        same(say(r), "2 2 7 3, 2 3 3 6, 6 3 7 6, 2 6 7 7");
        final Region own = new Region(0, 0, 4, 4);
        same(own.setPath(p, own) + " " + say(own), "true 2 2 4 4");
        p.addRect(4, 4, 9, 9, Path.Direction.CW);

        same(r.setPath(p, clip) + " " + say(r), "true 2 2 7 4, 2 4 9 7, 4 7 9 9");
        p.setFillType(Path.FillType.EVEN_ODD);
        same(r.setPath(p, clip) + " " + say(r), "true 2 2 7 4, 2 4 4 7, 7 4 9 7, 4 7 9 9");
        p.lineTo(Float.NaN, 1);
        same(r.setPath(p, clip) + " " + r.isEmpty(), "false true");
        final Path huge = new Path();
        huge.addRect(-1e9f, -1e9f, 1e9f, 1e9f, Path.Direction.CW);
        same(r.setPath(huge, clip) + " " + r.equals(clip), "true true");

        final Path circle = new Path();
        circle.addCircle(50, 50, 40, Path.Direction.CW);
        same(r.setPath(circle, clip) + " " + say(r.getBounds()), "true 10 10 90 90");
        for (int y = 0; y < 100; y++) {
            for (int x = 0; x < 100; x++) {
                final double from = Math.hypot(x + 0.5 - 50, y + 0.5 - 50) - 40;
                if (Math.abs(from) > 0.15 && r.contains(x, y) != from < 0) throw new AssertionError(x + ", " + y + " is " + from + " from the circle");
            }
        }
    }

    private static void outlines() {
        final Path p = new Path();
        same(new Region().getBoundaryPath(p) + " " + p.isEmpty() + " " + new Region().getBoundaryPath().isEmpty(), "false true true");
        same(new Region(1, 2, 3, 4).getBoundaryPath(p), true);
        final RectF bounds = new RectF();
        p.computeBounds(bounds, true);
        same(bounds.left + " " + bounds.top + " " + bounds.right + " " + bounds.bottom, "1.0 2.0 3.0 4.0");
        final Region clip = new Region(-5, -5, 40, 40);
        final Random random = new Random(6);
        for (int k = 0; k < 300; k++) {
            final Region r = frame(), back = new Region();
            for (int i = 0; i < k % 9; i++) {
                final int x = random.nextInt(12), y = random.nextInt(12);
                r.op(x, y, x + 1 + random.nextInt(8), y + 1 + random.nextInt(8), Region.Op.XOR);
            }
            final Path outline = r.getBoundaryPath();
            same(back.setPath(outline, clip) + " " + back, "true " + r);
            outline.setFillType(Path.FillType.EVEN_ODD);
            same(back.setPath(outline, clip) + " " + back, "true " + r);
        }
    }

    private static void parcel() {
        for (final Region r : new Region[] {new Region(), new Region(1, 2, 3, 4), frame()}) {
            final Parcel p = Parcel.obtain();
            r.writeToParcel(p, 0);
            p.writeInt(77);
            p.setDataPosition(0);
            same(Region.CREATOR.createFromParcel(p), r);
            same(p.readInt(), 77);
            p.recycle();
        }
        same(Region.CREATOR.newArray(2).length + " " + new Region().describeContents(), "2 0");
    }
}
