package axrb.test.platform;

import static axrb.test.platform.MainActivity.fails;
import static axrb.test.platform.MainActivity.same;

import android.graphics.Matrix;
import android.graphics.Path;
import android.graphics.PathIterator;
import android.graphics.RectF;
import java.util.ConcurrentModificationException;
import java.util.Locale;

/** What a Path consists of and says about itself. What is expected here is what Android 16's own class answers. */
final class Outlines {
    private Outlines() {}

    static void run() {
        contours();
        shapes();
        arcs();
        joined();
        answers();
        conics();
        lines();
        between();
        iterators();
    }

    /** Its verbs with their points. Of arcs and other curves only the end: they are conics on Android and cubics here. */
    private static String say(Path p) {
        final StringBuilder s = new StringBuilder();
        final float[] f = new float[8];
        for (final PathIterator i = p.getPathIterator(); i.hasNext(); ) {
            final int verb = i.next(f, 0);
            final int at = verb == PathIterator.VERB_MOVE ? 0 : verb == PathIterator.VERB_LINE ? 2 : verb == PathIterator.VERB_CUBIC ? 6 : 4;
            if (s.length() > 0) s.append(' ');
            s.append("MLCCCZ".charAt(verb));
            if (verb != PathIterator.VERB_CLOSE) s.append(number(f[at])).append(',').append(number(f[at + 1]));
        }
        return s.toString();
    }

    private static String number(float f) {
        final String s = String.format(Locale.ROOT, "%.2f", f + 0.0f).replaceAll("\\.?0+$", "");
        return s.equals("-0") ? "0" : s;
    }

    private static String say(RectF r) {
        return number(r.left) + " " + number(r.top) + " " + number(r.right) + " " + number(r.bottom);
    }

    private static String bounds(Path p) {
        final RectF r = new RectF(7, 7, 7, 7);
        p.computeBounds(r, true);
        return say(r);
    }

    private static Path lines(float... points) {
        final Path p = new Path();
        p.moveTo(points[0], points[1]);
        for (int i = 2; i < points.length; i += 2) p.lineTo(points[i], points[i + 1]);
        return p;
    }

    private static void contours() {
        final Path p = new Path();
        p.close();  // nothing to close
        same(p.isEmpty(), true);
        p.moveTo(1, 1);
        p.moveTo(2, 2);  // instead of the first
        p.lineTo(9, 5);
        p.close();
        p.close();  // it is
        same(say(p), "M2,2 L9,5 Z");
        p.setLastPoint(50, 60);  // the line's end, not the close
        same(say(p), "M2,2 L50,60 Z");
        p.rLineTo(1, 1);  // from where the closed contour started
        same(say(p), "M2,2 L50,60 Z M2,2 L3,3");
        p.close();
        p.rMoveTo(5, 5);
        p.setLastPoint(0, 1);
        p.rQuadTo(1, 1, 2, 0);
        same(say(p), "M2,2 L50,60 Z M2,2 L3,3 Z M0,1 C2,1");

        final Path q = new Path();
        q.moveTo(3, 4);
        q.close();
        q.setLastPoint(5, 6);
        q.rLineTo(1, 1);
        same(say(q), "M5,6 Z M5,6 L6,7");
        q.setFillType(Path.FillType.EVEN_ODD);
        q.reset();
        same(q.getFillType() + " " + q.isEmpty(), "EVEN_ODD true");
        q.rLineTo(1, 2);
        same(say(q), "M0,0 L1,2");
        q.rewind();
        same(q.getFillType() + " " + q.isEmpty(), "WINDING true");
        q.setLastPoint(1, 2);
        same(say(q), "M1,2");
    }

    private static void shapes() {
        final String[] want = {
                "M10,10 C5,20 C0,10 C5,0 C10,10 Z", "M10,10 C5,0 C0,10 C5,20 C10,10 Z",                                      // oval
                "M0,18 L0,2 C1,0 L9,0 C10,2 L10,18 C9,20 L1,20 C0,18 Z", "M0,2 L0,18 C1,20 L9,20 C10,18 L10,2 C9,0 L1,0 C0,2 Z",  // round rect
                "M0,10 C5,0 C10,10 C5,20 C0,10 Z", "M0,10 C5,20 C10,10 C5,0 C0,10 Z",                                      // round as an oval
                "M0,20 L0,0 L10,0 L10,20 Z", "M0,0 L0,20 L10,20 L10,0 Z",                                                 // not round
                "", "", "M0,0 L10,0 L10,20 L0,20 Z", "M0,0 L0,20 L10,20 L10,0 Z"};                                         // a radius below 0; rect
        for (int i = 0; i < want.length; i++) {
            final Path.Direction dir = i % 2 == 0 ? Path.Direction.CW : Path.Direction.CCW;
            final Path p = new Path();
            switch (i / 2) {
                case 0: p.addOval(0, 0, 10, 20, dir); break;
                case 1: p.addRoundRect(new RectF(10, 20, 0, 0), 1, 2, dir); break;  // sorted
                case 2: p.addRoundRect(0, 0, 10, 20, 5, 10, dir); break;
                case 3: p.addRoundRect(0, 0, 10, 20, 0, 5, dir); break;
                case 4: p.addRoundRect(0, 0, 10, 20, -1, 5, dir); break;
                default: p.addRect(0, 0, 10, 20, dir); break;
            }
            same(i + ": " + say(p), i + ": " + want[i]);
            if (i / 2 != 4) same(bounds(p), "0 0 10 20");
        }
        final Path p = new Path();
        p.addCircle(5, 5, 0, Path.Direction.CW);
        p.addCircle(5, 5, -1, Path.Direction.CW);
        same(p.isEmpty(), true);
        p.addRoundRect(0, 0, 10, 20, 50, 50, Path.Direction.CW);  // too much for its width: as round as possible
        same(say(p).replace(" L5,0", "").replace(" L5,20", ""), "M0,15 L0,5 C5,0 C10,5 L10,15 C5,20 C0,15 Z");
    }

    private static void arcs() {
        final Object[][] want = {  // start, sweep, arcTo from 10, 10, addArc
                {0, 90, "M10,10 C5,20", "M10,10 C5,20"},
                {30, 45, "M10,10 L9.33,15 C6.29,19.66", "M9.33,15 C6.29,19.66"},
                {-90, -90, "M10,10 L5,0 C0,10", "M5,0 C0,10"},
                {90, 180, "M10,10 L5,20 C0,10 C5,0", "M5,20 C0,10 C5,0"},
                {0, 360, "M10,10", "M10,10 C5,20 C0,10 C5,0 C10,10 Z"},  // arcTo takes the sweep modulo 360
                {90, -400, "M10,10 L5,20 C8.21,17.66", "M5,20 C10,10 C5,0 C0,10 C5,20 Z"},
                {30, 360, "M10,10 L9.33,15", "M9.33,15"},
                {45, 0, "M10,10 L8.54,17.07", ""}};
        for (final Object[] w : want) {
            final float start = (Integer) w[0], sweep = (Integer) w[1];
            final Path to = new Path(), add = new Path();
            to.moveTo(10, 10);
            to.arcTo(0, 0, 10, 20, start, sweep, false);
            add.addArc(new RectF(0, 0, 10, 20), start, sweep);
            same(start + " " + sweep + " arcTo " + say(to), start + " " + sweep + " arcTo " + w[2]);
            same(start + " " + sweep + " addArc " + say(add), start + " " + sweep + " addArc " + w[3]);
        }
        final Path p = new Path();
        p.arcTo(new RectF(10, 0, 0, 20), 0, 90);  // no oval
        same(p.isEmpty(), true);
        p.arcTo(0, 0, 10, 20, 0, 200, false);
        same(bounds(p), "0 6.58 10 20");
        p.arcTo(0, 0, 10, 20, 90, 90, true);
        same(say(p).endsWith("M5,20 C0,10"), true);
    }

    private static void joined() {
        final Path a = lines(1, 1, 2, 2), p = lines(0, 0, 5, 5), only = lines(7, 7);
        only.addPath(a);  // instead of the point
        same(say(only), "M1,1 L2,2");
        only.reset();
        only.moveTo(7, 7);
        only.addPath(a, 1, 0);
        same(say(only), "M7,7 M2,1 L3,2");
        p.close();

        p.addPath(a, 10, 20);
        p.rLineTo(1, 0);
        same(say(p), "M0,0 L5,5 Z M11,21 L12,22 L13,22");
        a.close();
        final Matrix m = new Matrix();
        m.setScale(2, 3);
        p.addPath(a, m);
        p.rLineTo(1, 0);  // from the start of what was added
        same(say(p), "M0,0 L5,5 Z M11,21 L12,22 L13,22 M2,3 L4,6 Z M2,3 L3,3");
        a.addPath(a);
        same(say(a), "M1,1 L2,2 Z M1,1 L2,2 Z");
        a.addPath(new Path());
        a.setFillType(Path.FillType.INVERSE_EVEN_ODD);

        final Path moved = new Path();
        a.offset(1, 2, moved);
        same(say(moved) + " " + moved.getFillType(), "M2,3 L3,4 Z M2,3 L3,4 Z INVERSE_EVEN_ODD");
        moved.offset(-1, 0);
        moved.rLineTo(0, 5);
        same(say(moved), "M1,3 L2,4 Z M1,3 L2,4 Z M1,3 L1,8");
        a.transform(m, moved);
        same(say(moved), "M2,3 L4,6 Z M2,3 L4,6 Z");
        a.transform(m);
        same(say(a), say(moved));
    }

    private static String rect(Path p) {
        final RectF r = new RectF();
        return p.isRect(r) ? say(r) : "no";
    }

    private static void answers() {
        final Path p = lines(5, 0, 10, 0, 10, 8, 0, 8, 0, 0);
        same(rect(p), "0 0 10 8");  // open, and from the middle of a side
        same(p.isRect(null), true);
        p.close();
        p.moveTo(3, 3);
        same(rect(p), "0 0 10 8");
        p.lineTo(4, 3);
        same(rect(p), "no");
        same(rect(lines(10, 8, 0, 8, 0, 0, 10, 0)), "0 0 10 8");
        same(rect(lines(0, 0, 10, 0, 10, 8, 0, 0)), "no");
        same(rect(lines(0, 0, 10, 0, 10, 8)), "no");
        same(rect(lines(0, 0, 10, 0, 10, 8, 5, 8, 5, 4)), "no");
        final Path shape = new Path();
        shape.addRect(1, 2, 3, 4, Path.Direction.CCW);
        same(rect(shape), "1 2 3 4");
        shape.addRect(1, 2, 3, 4, Path.Direction.CCW);
        same(rect(shape), "no");

        final Path round = new Path();
        same(round.isConvex(), true);
        round.addRoundRect(new RectF(0, 0, 10, 20), new float[] {1, 2, 0, 0, 3, 4, 8, 6}, Path.Direction.CW);
        same(round.isConvex(), true);
        round.addCircle(3, 3, 1, Path.Direction.CW);
        same(round.isConvex(), false);
        same(lines(0, 0, 10, 0, 10, 10).isConvex(), true);
        same(lines(0, 0, 10, 0, 3, 3, 0, 10).isConvex(), false);
        same(lines(0, -10, 6, 8, -10, -3, 10, -3, -6, 8).isConvex(), false);  // a star: always to the right, but around twice

        final RectF r = new RectF();
        final Path curve = lines(0, 0);
        curve.quadTo(10, 40, 20, 0);
        curve.computeBounds(r);
        same(say(r) + ", " + bounds(curve), "0 0 20 40, 0 0 20 40");  // the control point counts
        same(bounds(new Path()), "0 0 0 0");
        same(bounds(lines(1, 2, Float.POSITIVE_INFINITY, 3)), "0 0 0 0");
    }

    /** Its points satisfy the conic's equation, and weights without a curve give lines. */
    private static void conics() {
        for (final float w : new float[] {0.1f, 0.5f, 0.7071f, 2, 20}) {
            final Path p = lines(0, 0);
            p.conicTo(100, 0, 100, 100, w);
            final float[] a = p.approximate(0.01f);
            same(a.length > 30, true);
            float reach = 0;
            for (int i = 0; i < a.length; i += 3) {
                final double c = a[i + 2] / 100, b = a[i + 1] / 100 - c, f = 1 - b - c;
                // b² = 4 w² f c, as a distance: divided by how fast it changes
                final double off = b * b - 4 * w * w * f * c, dx = 2 * b + 4 * w * w * c, dy = -2 * b - 4 * w * w * f;
                final double distance = 100 * Math.abs(off) / Math.hypot(dx, dy);
                if (distance > 0.05) throw new AssertionError("weight " + w + ": " + a[i + 1] + ", " + a[i + 2] + " is " + distance + " off");
                reach = Math.max(reach, a[i + 1] - a[i + 2]);
            }
            near(reach, 100 * w / (1 + w), 0.05f);
        }
        final Path p = new Path();
        p.conicTo(1, 0, 1, 1, 0);
        p.conicTo(2, 1, 2, 2, Float.POSITIVE_INFINITY);
        p.rConicTo(1, 1, 2, 0, 1);
        same(say(p), "M0,0 L1,1 L2,1 L2,2 C4,2");
        same(bounds(p), "0 0 4 3");
    }

    private static void near(float got, float want, float by) {
        if (!(Math.abs(got - want) <= by)) throw new AssertionError("got <" + got + ">, want <" + want + "> within " + by);
    }

    private static void near(float[] got, float... want) {
        same(got.length, want.length);
        for (int i = 0; i < want.length; i++) near(got[i], want[i], 0.002f);
    }

    private static void lines() {
        near(new Path().approximate(0.5f), 0, 0, 0, 1, 0, 0);
        near(lines(3, 4).approximate(0.5f), 0, 3, 4, 1, 3, 4);
        final Path p = lines(3, 4, 5, 5, 5, 5);
        p.moveTo(9, 9);
        p.lineTo(10, 10);
        p.close();
        p.lineTo(4, 4);
        p.moveTo(70, 70);  // starts nothing
        near(p.approximate(0), 0, 3, 4, 0.18442f, 5, 5, 0.18442f, 9, 9, 0.30106f, 10, 10, 0.4177f, 9, 9, 0.4177f, 9, 9, 1, 4, 4);
        final Path s = lines(0, 0);
        s.cubicTo(0, 30, 30, -30, 30, 0);
        near(s.approximate(0.5f), 0, 0, 0, 0.093f, 0.337f, 4.614f, 0.153f, 1.289f, 7.383f, 0.191f, 2.769f, 8.569f, 0.23f, 4.688f, 8.438f, 0.346f, 9.492f, 5.273f, 0.5f, 15, 0,
                0.654f, 20.508f, -5.273f, 0.77f, 25.313f, -8.437f, 0.809f, 27.231f, -8.569f, 0.847f, 28.711f, -7.383f, 0.907f, 29.663f, -4.614f, 1, 30, 0);
        fails(IllegalArgumentException.class, () -> s.approximate(-1));
    }

    private static void between() {
        final Path a = lines(0, 0, 10, 0), b = lines(0, 0, 20, 40), out = lines(9, 9);
        same(a.isInterpolatable(b), true);
        same(a.interpolate(b, 0.25f, out), true);
        same(say(out), "M0,0 L17.5,30");  // a quarter of the first
        a.setFillType(Path.FillType.EVEN_ODD);
        same(a.interpolate(b, 1, out), true);
        same(say(out), say(a));
        b.quadTo(1, 1, 2, 2);
        same(a.isInterpolatable(b), false);
        same(new Path().interpolate(b, 0.5f, out), false);
        same(say(out), say(a));
    }

    private static void iterators() {
        final Path p = lines(0, 0, 3, 4);
        p.close();
        final int id = p.getGenerationId();
        same(p.getGenerationId(), id);
        same(new Path(p).getGenerationId(), id);
        final PathIterator i = p.getPathIterator();
        same(i.peek() + " " + i.next().getVerb() + " " + i.peek(), PathIterator.VERB_MOVE + " " + PathIterator.VERB_MOVE + " " + PathIterator.VERB_LINE);
        same(i.hasNext(), true);
        final float[] points = new float[10];
        same(i.next(points, 2), PathIterator.VERB_LINE);
        same(points[2] + " " + points[3] + " " + points[4] + " " + points[5], "0.0 0.0 3.0 4.0");  // the start too
        same(i.next().getVerb(), PathIterator.VERB_CLOSE);
        same(i.hasNext() + " " + i.next().getVerb() + " " + i.next().getVerb(), "false " + PathIterator.VERB_DONE + " " + PathIterator.VERB_DONE);
        fails(ArrayIndexOutOfBoundsException.class, () -> p.getPathIterator().next(new float[7], 0));
        final PathIterator old = p.getPathIterator();
        p.lineTo(1, 1);
        same(p.getGenerationId() == id, false);
        fails(ConcurrentModificationException.class, old::hasNext);
        fails(ConcurrentModificationException.class, old::next);
    }
}
