package axrb.test.platform;

import static axrb.test.platform.MainActivity.fails;
import static axrb.test.platform.MainActivity.same;

import android.graphics.Matrix;
import android.graphics.Path;
import android.graphics.PathMeasure;
import android.graphics.RectF;

/** PathMeasure. The numbers of the curves are what Android 16's own class says for them. */
final class Measures {
    private Measures() {}

    static void run() {
        curves();
        shapes();
        parts();
        contours();
        nothing();
    }

    static void near(float got, float want, float by) {
        if (!(Math.abs(got - want) <= by)) throw new AssertionError("got <" + got + ">, want <" + want + "> within " + by);
    }

    private static Path curvy() {
        final Path p = new Path();
        p.moveTo(10, 20);
        p.quadTo(60, 120, 110, 20);
        p.cubicTo(110, 80, 200, -60, 200, 90);
        p.close();
        return p;
    }

    private static void curves() {
        final float[] android = {  // distance, position, direction
                0, 10, 20, 0.4472136f, 0.8944272f,
                100, 83.09023f, 59.336823f, 0.7346085f, -0.67849123f,
                200, 148.22485f, 24.173481f, 0.9061632f, -0.42292815f,
                300, 199.87924f, 80.8052f, 0.02720604f, 0.99962986f,
                400, 114.62731f, 58.546906f, -0.9383431f, -0.34570536f,
                500, 20.793015f, 23.976372f, -0.9383431f, -0.34570536f};
        final PathMeasure m = new PathMeasure(curvy(), false);
        near(m.getLength(), 511.5022f, 0.001f);
        same(m.isClosed(), true);
        final float[] pos = new float[2], tan = new float[2];
        for (int i = 0; i < android.length; i += 5) {
            same(m.getPosTan(android[i], pos, tan), true);
            for (int k = 0; k < 2; k++) {
                near(pos[k], android[i + 1 + k], 0.001f);
                near(tan[k], android[i + 3 + k], 0.0001f);
            }
        }
        m.getPosTan(-5, pos, null);
        same(pos[0] + " " + pos[1], "10.0 20.0");
        m.getPosTan(1000, pos, null);  // the end of a closed contour is its start
        near(pos[0], 10, 0.001f);
        near(pos[1], 20, 0.001f);
    }

    private static void shapes() {
        final float[] pos = new float[2], tan = new float[2];
        final Path p = new Path();
        p.addCircle(0, 0, 100, Path.Direction.CW);
        final PathMeasure m = new PathMeasure(p, false);
        final double round = 200 * Math.PI;
        near(m.getLength(), (float) round, 1.1f);  // Android: 627.303
        for (int i = 0; i < 360; i++) {
            m.getPosTan(m.getLength() * i / 360, pos, tan);
            final double a = Math.toRadians(i);
            near(pos[0], (float) (100 * Math.cos(a)), 0.4f);
            near(pos[1], (float) (100 * Math.sin(a)), 0.4f);
            near(tan[0], (float) -Math.sin(a), 0.004f);
            near(tan[1], (float) Math.cos(a), 0.004f);
        }
        // y = x * x from 0 to 100, a hundred times as wide as high, whose length is known.
        final Path parabola = new Path();
        parabola.quadTo(50, 0, 100, 100);
        m.setPath(parabola, false);
        near(m.getLength(), (float) (50 * (Math.sqrt(5) + Math.log(2 + Math.sqrt(5)) / 2)), 0.5f);
        // A line, with every combination of the matrix' flags.
        final Path line = new Path();
        line.lineTo(3, 4);
        m.setPath(line, false);
        same(m.getLength() + " " + m.isClosed(), "5.0 false");
        final String[] want = {"[1.0, 0.0, 0.0][0.0, 1.0, 0.0]", "[1.0, 0.0, 1.5][0.0, 1.0, 2.0]", "[0.6, -0.8, 0.0][0.8, 0.6, 0.0]", "[0.6, -0.8, 1.5][0.8, 0.6, 2.0]"};
        for (int flags = 0; flags < 4; flags++) {
            final Matrix x = new Matrix();
            x.setScale(5, 5);
            same(m.getMatrix(2.5f, x, flags), true);
            same(x.toShortString(), want[flags] + "[0.0, 0.0, 1.0]");
        }
    }

    private static void parts() {
        final PathMeasure m = new PathMeasure(curvy(), false);
        final Path part = new Path();
        same(m.getSegment(50, 250, part, true), true);
        final PathMeasure of = new PathMeasure(part, false);
        near(of.getLength(), 199.62776f, 0.001f);
        final RectF b = new RectF();
        part.computeBounds(b, true);
        near(b.left, 38.582146f, 0.001f);
        near(b.top, -13.387329f, 0.001f);
        near(b.right, 191.22748f, 0.001f);
        near(b.bottom, 91.417854f, 0.001f);
        // Every place of the part is the same place of the whole.
        final float[] got = new float[2], want = new float[2];
        for (int d = 0; d <= 199; d++) {
            of.getPosTan(d, got, null);
            m.getPosTan(50 + d, want, null);
            near(got[0], want[0], 0.6f);
            near(got[1], want[1], 0.6f);
        }
        // Two parts without a move between them are one contour: the way around the start of a ring.
        final Path ring = new Path(), over = new Path();
        ring.addCircle(0, 0, 100, Path.Direction.CCW);
        m.setPath(ring, false);
        final float round = m.getLength();
        same(m.getSegment(round * 0.75f, round, over, true), true);
        same(m.getSegment(0, round * 0.25f, over, false), true);
        of.setPath(over, false);
        near(of.getLength(), round / 2, 0.5f);
        same(of.nextContour(), false);
        // What cannot be a part leaves the path alone.
        for (float[] none : new float[][] {{5, 5}, {6, 5}, {round, round + 5}, {-5, 0}, {Float.NaN, 5}, {0, Float.NaN}}) {
            final Path untouched = new Path();
            same(m.getSegment(none[0], none[1], untouched, true), false);
            same(untouched.isEmpty(), true);
        }
    }

    private static void contours() {
        final Path p = new Path();
        p.moveTo(1, 1);
        p.lineTo(1, 1);  // without a length: left out
        p.moveTo(0, 0);
        p.lineTo(7, 0);
        p.moveTo(5, 5);
        p.close();
        p.addRect(10, 10, 20, 30, Path.Direction.CW);
        final PathMeasure m = new PathMeasure(p, false);
        p.lineTo(500, 500);  // later than the measure
        same(m.getLength() + " " + m.isClosed(), "7.0 false");
        final Path all = new Path();
        same(m.getSegment(1, 3, all, true), true);
        same(m.nextContour(), true);
        same(m.getLength() + " " + m.isClosed(), "60.0 true");
        same(m.getSegment(5, 15, all, true), true);
        same(m.nextContour(), false);
        same(m.getLength() + " " + m.isClosed(), "0.0 false");
        final PathMeasure both = new PathMeasure(all, true);  // the parts of both contours, closed by the measure
        same(both.getLength() + " " + both.isClosed(), "4.0 true");
        same(both.nextContour(), true);
        near(both.getLength(), (float) (10 + Math.hypot(5, 5)), 0.0001f);
        // Many pieces: a zigzag.
        final Path zigzag = new Path();
        for (int i = 1; i <= 50000; i++) zigzag.lineTo(i * 3, (i & 1) * 4);
        m.setPath(zigzag, false);
        near(m.getLength(), 250000, 0.1f);
        final float[] pos = new float[2];
        m.getPosTan(123456.25f, pos, null);
        near(pos[0], 123456.25f * 3 / 5, 0.02f);
    }

    private static void nothing() {
        final float[] pos = {8, 9};
        final Matrix x = new Matrix();
        final Path dst = new Path();
        final Path nan = new Path();
        nan.lineTo(Float.NaN, 5);
        nan.moveTo(0, 0);
        nan.lineTo(5, 5);
        final Path huge = new Path();
        huge.lineTo(3e38f, 3e38f);
        for (PathMeasure m : new PathMeasure[] {new PathMeasure(), new PathMeasure(null, true), new PathMeasure(new Path(), true), new PathMeasure(nan, false),
                new PathMeasure(huge, false)}) {
            same(m.getLength() + " " + m.isClosed() + m.nextContour() + m.getPosTan(0, pos, pos) + m.getMatrix(0, x, 3) + m.getSegment(0, 1, dst, true),
                    "0.0 falsefalsefalsefalsefalse");
        }
        same(pos[0] + " " + pos[1] + dst.isEmpty() + x.isIdentity(), "8.0 9.0truetrue");
        final PathMeasure line = new PathMeasure(curvy(), false);
        same(line.getPosTan(Float.NaN, pos, null), false);
        fails(ArrayIndexOutOfBoundsException.class, () -> line.getPosTan(0, new float[1], null));
        fails(ArrayIndexOutOfBoundsException.class, () -> line.getPosTan(0, null, new float[1]));
        line.setPath(null, false);
        same(line.getLength(), 0f);
    }
}
