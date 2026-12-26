package axrb.test.platform;

import static axrb.test.platform.MainActivity.same;

import android.graphics.Matrix;
import android.graphics.Path;
import android.graphics.PathIterator;
import android.graphics.RectF;

/** Path.op: whether the result covers what the two paths cover together, in common, and so on, point by point. */
final class Unions {
    private static final int SIZE = 100;
    /** Points this near to an outline are left out: a result's curves need not be the same to the last bit. */
    private static final float NEAR = 0.06f;
    private static final float[][] AROUND = {{0, 0}, {NEAR, 0}, {-NEAR, 0}, {0, NEAR}, {0, -NEAR}};

    private Unions() {}

    static void run() {
        rects();
        areas("rect and circle", rect(10, 20, 70, 80), circle(65, 60, 30));
        areas("star and ring", star(), ring());
        areas("curves", tangle(), roundRect());
        areas("one path twice", tangle(), tangle());
        final Path moved = ring();
        moved.offset(3, 0);
        areas("a moved copy", ring(), moved);
        final Path row = rect(0, 10, 30, 50);
        row.addRect(60, 10, 90, 50, Path.Direction.CCW);
        areas("side by side", row, rect(30, 10, 60, 60));
        areas("corner to corner", star(), corner());
        areas("no area", rect(10, 10, 60, 60), line());
        scaled(0.001f, 0);
        scaled(1000, 0);
        scaled(1, 3000);
        many();
        nothing();
    }

    // --- shapes -----------------------------------------------------------------------------

    private static Path rect(float left, float top, float right, float bottom) {
        final Path p = new Path();
        p.addRect(left, top, right, bottom, Path.Direction.CW);
        return p;
    }

    private static Path circle(float x, float y, float radius) {
        final Path p = new Path();
        p.addCircle(x, y, radius, Path.Direction.CW);
        return p;
    }

    /** Crosses itself: its middle is inside for WINDING only. Not closed. */
    private static Path star() {
        final Path p = new Path();
        for (int i = 0; i < 5; i++) {
            final double a = Math.PI * 4 * i / 5;
            if (i == 0) p.moveTo(50, 5);
            else p.lineTo((float) (50 + 45 * Math.sin(a)), (float) (50 - 45 * Math.cos(a)));
        }
        return p;
    }

    private static Path ring() {
        final Path p = circle(55, 45, 38);
        p.addCircle(55, 45, 20, Path.Direction.CCW);
        return p;
    }

    private static Path roundRect() {
        final Path p = new Path();
        p.addRoundRect(new RectF(15, 25, 85, 75), new float[] {20, 10, 0, 0, 25, 25, 5, 5}, Path.Direction.CCW);
        return p;
    }

    private static Path tangle() {
        final Path p = new Path();
        p.moveTo(5, 50);
        p.cubicTo(5, -40, 120, 130, 90, 10);
        p.quadTo(60, 100, 20, 90);
        p.cubicTo(100, 90, -40, 10, 60, 15);
        p.close();
        p.moveTo(40, 40);
        p.quadTo(95, 40, 70, 95);
        p.lineTo(30, 60);
        return p;
    }

    /** Meets a point of the star with its own corner. */
    private static Path corner() {
        final Path p = new Path();
        p.moveTo(50, 5);
        p.lineTo(80, 0);
        p.lineTo(90, 90);
        return p;
    }

    private static Path line() {
        final Path p = new Path();
        p.moveTo(0, 0);
        p.lineTo(80, 70);
        p.moveTo(20, 20);
        p.lineTo(50, 20);
        p.close();
        return p;
    }

    // --- areas ------------------------------------------------------------------------------

    /** How often the path goes around each point of a grid, clockwise minus counterclockwise, and how many lines are left of it. */
    private static int[][] turns(Path path, float scale, float far, float dx, float dy) {
        final int[][] turns = new int[2][SIZE * SIZE];
        final float[] p = new float[8];
        float startX = 0, startY = 0, x = 0, y = 0;
        for (final PathIterator i = path.getPathIterator(); i.hasNext(); ) {
            final int verb = i.next(p, 0);
            for (int k = 0; k < (verb == PathIterator.VERB_CONIC ? 6 : 8); k++) p[k] = (p[k] - far) / scale;
            if (verb == PathIterator.VERB_MOVE || verb == PathIterator.VERB_CLOSE) {
                line(turns, x, y, startX, startY, dx, dy);
                if (verb == PathIterator.VERB_MOVE) {
                    startX = p[0];
                    startY = p[1];
                }
                x = startX;
                y = startY;
                continue;
            }
            final int steps = verb == PathIterator.VERB_LINE ? 1 : 64;
            for (int k = 1; k <= steps; k++) {
                final float t = (float) k / steps, u = 1 - t;
                float toX, toY;
                if (verb == PathIterator.VERB_LINE) {
                    toX = p[2];
                    toY = p[3];
                } else if (verb == PathIterator.VERB_CUBIC) {
                    toX = u * u * u * p[0] + 3 * u * u * t * p[2] + 3 * u * t * t * p[4] + t * t * t * p[6];
                    toY = u * u * u * p[1] + 3 * u * u * t * p[3] + 3 * u * t * t * p[5] + t * t * t * p[7];
                } else {
                    final float w = verb == PathIterator.VERB_CONIC ? p[6] : 1, all = u * u + 2 * u * t * w + t * t;
                    toX = (u * u * p[0] + 2 * u * t * w * p[2] + t * t * p[4]) / all;
                    toY = (u * u * p[1] + 2 * u * t * w * p[3] + t * t * p[5]) / all;
                }
                line(turns, x, y, toX, toY, dx, dy);
                x = toX;
                y = toY;
            }
        }
        line(turns, x, y, startX, startY, dx, dy);
        for (final int[] rows : turns) {
            for (int i = 0; i < rows.length; i++) {
                if (i % SIZE != 0) rows[i] += rows[i - 1];
            }
        }
        return turns;
    }

    private static void line(int[][] turns, float x0, float y0, float x1, float y1, float dx, float dy) {
        final float top = Math.min(y0, y1), bottom = Math.max(y0, y1);
        for (int row = Math.max(0, (int) Math.ceil(top - 0.5f - dy)); row < SIZE; row++) {
            final float y = row + 0.5f + dy;
            if (y >= bottom) break;
            if (y < top) continue;
            final float x = x0 + (y - y0) / (y1 - y0) * (x1 - x0);
            final int column = Math.max(0, (int) Math.ceil(x - 0.5f - dx));
            if (column >= SIZE) continue;
            turns[0][row * SIZE + column] += y1 > y0 ? 1 : -1;
            turns[1][row * SIZE + column]++;
        }
    }

    private static boolean inside(int[][] turns, int point, Path.FillType type) {
        switch (type) {
            case WINDING: return turns[0][point] != 0;
            case EVEN_ODD: return (turns[1][point] & 1) != 0;
            case INVERSE_WINDING: return turns[0][point] == 0;
            default: return (turns[1][point] & 1) == 0;
        }
    }

    private static boolean result(Path.Op op, boolean a, boolean b) {
        switch (op) {
            case DIFFERENCE: return a && !b;
            case INTERSECT: return a && b;
            case UNION: return a || b;
            case XOR: return a != b;
            default: return b && !a;
        }
    }

    /** All operations with all fill types of both. */
    private static void areas(String name, Path a, Path b) {
        areas(name, a, b, 1, 0);
    }

    private static void areas(String name, Path a, Path b, float scale, float far) {
        final int[][][] as = new int[AROUND.length][][], bs = new int[AROUND.length][][];
        for (int k = 0; k < AROUND.length; k++) {
            as[k] = turns(a, scale, far, AROUND[k][0], AROUND[k][1]);
            bs[k] = turns(b, scale, far, AROUND[k][0], AROUND[k][1]);
        }
        for (final Path.FillType aType : Path.FillType.values()) {
            for (final Path.FillType bType : Path.FillType.values()) {
                a.setFillType(aType);
                b.setFillType(bType);
                for (final Path.Op op : Path.Op.values()) {
                    final String what = name + ", " + aType + " " + op + " " + bType;
                    final Path out = new Path();
                    if (!out.op(a, b, op)) throw new AssertionError(what + ": did not work");
                    final boolean outside = result(op, a.isInverseFillType(), b.isInverseFillType());
                    same(what + ": " + out.getFillType(), what + ": " + (outside ? "INVERSE_EVEN_ODD" : "EVEN_ODD"));
                    final int[][] got = turns(out, scale, far, 0, 0);
                    for (int i = 0; i < SIZE * SIZE; i++) {
                        final boolean want = result(op, inside(as[0], i, aType), inside(bs[0], i, bType));
                        if (inside(got, i, out.getFillType()) == want) continue;
                        boolean near = false;
                        for (int k = 1; k < AROUND.length; k++) near |= result(op, inside(as[k], i, aType), inside(bs[k], i, bType)) != want;
                        if (!near) throw new AssertionError(what + ": the point " + i % SIZE + ", " + i / SIZE + " should be " + (want ? "inside" : "outside"));
                    }
                }
            }
        }
    }

    private static void scaled(float scale, float far) {
        final Matrix m = new Matrix();
        m.setScale(scale, scale);
        m.postTranslate(far, far);
        final Path a = tangle(), b = ring();
        a.transform(m);
        b.transform(m);
        areas(scale + " times as large at " + far, a, b, scale, far);
    }

    // --- results ----------------------------------------------------------------------------

    private static String bounds(Path p) {
        final RectF r = new RectF();
        p.computeBounds(r, true);
        return r.left + " " + r.top + " " + r.right + " " + r.bottom;
    }

    private static void rects() {
        final Path p = rect(0, 0, 60, 40);
        same(p.op(rect(20, 10, 90, 90), Path.Op.INTERSECT), true);
        same(bounds(p), "20.0 10.0 60.0 40.0");
        int corners = 0;
        for (final PathIterator i = p.getPathIterator(); i.hasNext(); ) {
            final int verb = i.next().getVerb();
            if (verb == PathIterator.VERB_LINE || verb == PathIterator.VERB_MOVE) corners++;
        }
        if (corners < 4 || corners > 5) throw new AssertionError(corners + " points for a rectangle");

        same(p.op(rect(60, 10, 70, 40), Path.Op.UNION), true);  // they share a side: one rectangle, without a line in the middle
        same(bounds(p), "20.0 10.0 70.0 40.0");
        final Path other = new Path();
        same(other.op(p, rect(0, 0, 100, 100), Path.Op.DIFFERENCE), true);
        same(other.isEmpty(), true);
        same(bounds(p), "20.0 10.0 70.0 40.0");  // the operands stay
    }

    /** As a program does that puts a shape together: each result is the next operand. */
    private static void many() {
        final Path all = new Path();
        for (int i = 0; i < 12; i++) {
            final double a = Math.PI * 2 * i / 12;
            same(all.op(circle((float) (50 + 30 * Math.cos(a)), (float) (50 + 30 * Math.sin(a)), 12), Path.Op.UNION), true);
        }
        same(all.op(rect(45, 0, 55, 100), Path.Op.DIFFERENCE), true);
        final int[][] turns = turns(all, 1, 0, 0, 0);
        for (final int[] want : new int[][] {{80, 50, 1}, {20, 50, 1}, {50, 20, 0}, {50, 50, 0}, {30, 50, 1}, {35, 50, 0}, {65, 24, 1}, {5, 5, 0}, {35, 76, 1}}) {
            same(want[0] + " " + want[1] + " " + inside(turns, want[1] * SIZE + want[0], all.getFillType()), want[0] + " " + want[1] + " " + (want[2] == 1));
        }
    }

    private static void nothing() {
        final Path empty = new Path(), p = new Path();
        same(p.op(empty, rect(1, 2, 3, 4), Path.Op.UNION), true);
        same(bounds(p), "1.0 2.0 3.0 4.0");
        same(p.op(empty, Path.Op.INTERSECT), true);
        same(p.isEmpty(), true);
        same(p.op(empty, empty, Path.Op.XOR), true);
        same(p.isEmpty(), true);
        empty.setFillType(Path.FillType.INVERSE_WINDING);  // everything
        same(p.op(rect(1, 2, 3, 4), empty, Path.Op.INTERSECT), true);
        same(bounds(p) + " " + p.getFillType(), "1.0 2.0 3.0 4.0 EVEN_ODD");

        final Path broken = rect(0, 0, 5, 5);
        broken.lineTo(Float.NaN, 3);
        same(p.op(broken, Path.Op.UNION), false);
        same(bounds(p) + " " + p.getFillType(), "1.0 2.0 3.0 4.0 EVEN_ODD");  // as it was
    }
}
