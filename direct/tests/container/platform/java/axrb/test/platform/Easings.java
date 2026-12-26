package axrb.test.platform;

import static axrb.test.platform.MainActivity.fails;

import android.content.Context;
import android.graphics.Path;
import android.view.InflateException;
import android.view.animation.AnimationUtils;
import android.view.animation.Interpolator;
import android.view.animation.PathInterpolator;

/** PathInterpolator. The expected numbers are those of Android 16's own class. */
final class Easings {
    private Easings() {}

    static void run(Context context) {
        paths();
        points();
        wrong();
        resources(context);
    }

    /** Its values at 0, 0.1, 0.25, 0.5, 0.75, 0.9 and 1. */
    private static void at(String what, Interpolator i, double... want) {
        final float[] t = {0, 0.1f, 0.25f, 0.5f, 0.75f, 0.9f, 1};
        for (int k = 0; k < t.length; k++) {
            final float got = i.getInterpolation(t[k]);
            if (!(Math.abs(got - want[k]) < 0.0001)) throw new AssertionError(what + " at " + t[k] + ": got " + got + ", want " + want[k]);
        }
    }

    private static Path steps() {
        final Path path = new Path();
        path.lineTo(0.25f, 0.25f);
        path.moveTo(0.25f, 0.5f);
        path.lineTo(1, 1);
        return path;
    }

    private static Path slowEnd() {
        final Path path = new Path();
        path.moveTo(0, 0);
        path.cubicTo(0.05f, 0, 0.15f, 0.05f, 0.2f, 0.4f);
        path.cubicTo(0.25f, 0.8f, 0.3f, 1, 1, 1);
        return path;
    }

    private static void paths() {
        final Interpolator jump = new PathInterpolator(steps());
        at("a jump", jump, 0, 0.1, 0.5, 0.666667, 0.833333, 0.933333, 1);
        at("a slow end", new PathInterpolator(slowEnd()), 0, 0.068750, 0.669130, 0.935432, 0.988590, 0.998107, 1);
        final Path beyond = new Path();
        beyond.quadTo(0.3f, 1.8f, 0.6f, 1.2f);
        beyond.lineTo(0.6f, 0.8f);
        beyond.lineTo(1, 1);
        at("beyond the end", new PathInterpolator(beyond), 0, 0.532812, 1.082812, 1.332813, 0.875, 0.95, 1);
        // Outside of 0 to 1 it stays at the ends.
        if (jump.getInterpolation(-1) != 0 || jump.getInterpolation(2) != 1) throw new AssertionError("outside");
    }

    private static void points() {
        at("one point", new PathInterpolator(0.8f, 0.1f), 0, 0.016176, 0.056416, 0.177632, 0.417253, 0.682076, 1);
        at("two points", new PathInterpolator(0.4f, 0, 0.2f, 1), 0, 0.026072, 0.236903, 0.775105, 0.959057, 0.993628, 1);
    }

    private static void wrong() {
        final Path late = new Path();
        late.moveTo(0.1f, 0);
        late.lineTo(1, 1);
        fails(IllegalArgumentException.class, () -> new PathInterpolator(late));
        final Path early = new Path();
        early.lineTo(0.9f, 1);
        fails(IllegalArgumentException.class, () -> new PathInterpolator(early));
        final Path back = new Path();
        back.lineTo(0.6f, 0.5f);
        back.lineTo(0.5f, 0.6f);
        back.lineTo(1, 1);
        fails(IllegalArgumentException.class, () -> new PathInterpolator(back));
        final Path gap = new Path();
        gap.lineTo(0.25f, 0.25f);
        gap.moveTo(0.5f, 0.5f);
        gap.lineTo(1, 1);
        fails(IllegalArgumentException.class, () -> new PathInterpolator(gap));
        fails(IllegalArgumentException.class, () -> new PathInterpolator(new Path()));
    }

    private static void resources(Context context) {
        at("a path in XML", AnimationUtils.loadInterpolator(context, R.interpolator.slow_end), 0, 0.068750, 0.669130, 0.935432, 0.988590, 0.998107, 1);
        at("two points in XML", AnimationUtils.loadInterpolator(context, R.interpolator.two_points), 0, 0.026072, 0.236903, 0.775105, 0.959057, 0.993628, 1);
        fails(InflateException.class, () -> AnimationUtils.loadInterpolator(context, R.interpolator.half_a_point));
    }
}
