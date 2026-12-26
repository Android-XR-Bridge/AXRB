package axrb.test.platform;

import static axrb.test.platform.MainActivity.same;

import android.graphics.Insets;
import android.graphics.Point;
import android.graphics.PointF;
import android.graphics.Rect;
import android.graphics.RectF;

/** Rectangles, points and insets: the parts that were always 0, false or null. */
final class Rects {
    static void values() {
        final Rect r = new Rect(1, 2, 10, 20);
        same(Rect.intersects(r, new Rect(9, 19, 30, 30)) + " " + Rect.intersects(r, new Rect(10, 2, 30, 30)) + " " + Rect.intersects(r, new Rect()),
                "true false false");
        same(r.contains(1, 2, 10, 20) + " " + r.contains(1, 2, 11, 20) + " " + new Rect().contains(0, 0, 0, 0), "true false false");
        r.union(-5, 25);
        r.union(3, 3);
        same(r, new Rect(-5, 2, 10, 25));
        r.inset(Insets.of(1, 2, 3, 4));
        same(r, new Rect(-4, 4, 7, 21));
        same(r.flattenToString(), "-4 4 7 21");
        same(Rect.unflattenFromString(r.flattenToString()), r);
        same(Rect.unflattenFromString("1 2 3") + " " + Rect.unflattenFromString("a b c d") + " " + Rect.unflattenFromString(null), "null null null");
        same(new RectF(1, 2.5f, 3, 4).toShortString(), "[1.0,2.5][3.0,4.0]");
        final PointF from = new PointF(1.5f, 2), copy = new PointF(from);
        from.x = 9;
        same(copy, new PointF(1.5f, 2));
        same(new Point(new Point(3, 4)), new Point(3, 4));

        final Insets a = Insets.of(1, 20, 3, 40), b = Insets.of(10, 2, 30, 4);
        same(Insets.add(a, b), Insets.of(11, 22, 33, 44));
        same(Insets.subtract(a, b), Insets.of(-9, 18, -27, 36));
        same(Insets.max(a, b), Insets.of(10, 20, 30, 40));
        same(Insets.min(a, b), Insets.of(1, 2, 3, 4));
        same(Insets.subtract(a, a) == Insets.NONE, true);
    }
}
