package axrb.test.platform;

import static axrb.test.platform.MainActivity.fails;
import static axrb.test.platform.MainActivity.same;

import android.animation.Animator;
import android.animation.AnimatorListenerAdapter;
import android.animation.BidirectionalTypeConverter;
import android.animation.ObjectAnimator;
import android.animation.PropertyValuesHolder;
import android.animation.TypeConverter;
import android.animation.TypeEvaluator;
import android.animation.ValueAnimator;
import android.app.Activity;
import android.graphics.Path;
import android.graphics.PointF;
import android.util.Property;
import android.view.View;
import android.view.animation.LinearInterpolator;
import java.util.concurrent.CountDownLatch;
import java.util.concurrent.TimeUnit;

/** Animations along a path. */
final class PathAnimations {
    private PathAnimations() {}

    public static final class Ball {
        String at = "";
        float x;
        float y;

        public void setX(float x) {
            this.x = x;
        }

        public void setY(float y) {
            this.y = y;
        }

        public void setLeft(int left) {
            x = left;
        }

        public void setTop(int top) {
            y = top;
        }

        public void setCenter(PointF p) {
            x = p.x;
            y = p.y;
        }

        public void setAt(String at) {
            this.at = at;
        }

        public String getAt() {
            return at;
        }
    }

    private static final Property<Ball, PointF> CENTER = new Property<Ball, PointF>(PointF.class, "middle") {
        @Override
        public PointF get(Ball ball) {
            return new PointF(ball.x, ball.y);
        }

        @Override
        public void set(Ball ball, PointF p) {
            ball.setCenter(p);
        }
    };

    private static final Property<Ball, Integer> LEFT = new Property<Ball, Integer>(Integer.class, "l") {
        @Override
        public Integer get(Ball ball) {
            return (int) ball.x;
        }

        @Override
        public void set(Ball ball, Integer x) {
            ball.x = x;
        }
    };

    private static final Property<Ball, Integer> TOP = new Property<Ball, Integer>(Integer.class, "t") {
        @Override
        public Integer get(Ball ball) {
            return (int) ball.y;
        }

        @Override
        public void set(Ball ball, Integer y) {
            ball.y = y;
        }
    };

    private static final BidirectionalTypeConverter<PointF, String> TEXT = new BidirectionalTypeConverter<PointF, String>(PointF.class, String.class) {
        @Override
        public String convert(PointF p) {
            return p.x + " " + p.y;
        }

        @Override
        public PointF convertBack(String s) {
            final String[] numbers = s.split(" ");
            return new PointF(Float.parseFloat(numbers[0]), Float.parseFloat(numbers[1]));
        }
    };

    static void run(Activity activity) throws Exception {
        numbers();
        points();
        converted();
        wrong();
        view(activity);
    }

    /** 100 to the right, then 300 down. */
    private static Path corner() {
        final Path path = new Path();
        path.lineTo(100, 0);
        path.lineTo(100, 300);
        return path;
    }

    private static void go(ValueAnimator a, float fraction) {
        a.setInterpolator(new LinearInterpolator());
        a.setCurrentFraction(fraction);
    }

    private static void at(ObjectAnimator a, Ball ball, float fraction, float x, float y) {
        go(a, fraction);
        same(fraction + ": " + ball.x + " " + ball.y, fraction + ": " + x + " " + y);
    }

    private static void corner(ObjectAnimator a, Ball ball) {
        at(a, ball, 0.125f, 50, 0);
        at(a, ball, 0.25f, 100, 0);
        at(a, ball, 0.5f, 100, 100);
        at(a, ball, 1, 100, 300);
        at(a, ball, 0, 0, 0);
    }

    private static void numbers() {
        final Ball ball = new Ball();
        corner(ObjectAnimator.ofFloat(ball, "x", "y", corner()), ball);
        corner(ObjectAnimator.ofInt(ball, "left", "top", corner()), ball);
        corner(ObjectAnimator.ofInt(ball, LEFT, TOP, corner()), ball);
        // Whole numbers are rounded, not cut.
        final Path small = new Path();
        small.lineTo(3, -3);
        at(ObjectAnimator.ofInt(ball, "left", "top", small), ball, 0.9f, 3, -3);
        final ObjectAnimator first = ObjectAnimator.ofFloat(ball, "x", "y", corner());
        final Ball other = new Ball();
        final ObjectAnimator second = first.clone();
        second.setTarget(other);
        at(first, ball, 0.125f, 50, 0);
        at(second, other, 0.5f, 100, 100);
        same(ball.x + " " + ball.y, "50.0 0.0");
        // Beyond the end it goes on straight.
        first.setInterpolator(t -> 1.1f);
        first.setCurrentFraction(0.5f);
        same(Math.round(ball.x) + " " + Math.round(ball.y), "100 340");
        final Path circle = new Path();
        circle.addCircle(0, 0, 100, Path.Direction.CW);
        final ObjectAnimator round = ObjectAnimator.ofFloat(ball, "x", "y", circle);
        for (int i = 0; i <= 16; i++) {
            go(round, i / 16f);
            final double angle = Math.PI * i / 8;
            if (Math.hypot(ball.x - 100 * Math.cos(angle), ball.y - 100 * Math.sin(angle)) > 0.6) throw new AssertionError(i + ": " + ball.x + " " + ball.y);
        }
    }

    private static void points() {
        final Ball ball = new Ball();
        corner(ObjectAnimator.ofObject(ball, "center", (TypeConverter<PointF, ?>) null, corner()), ball);
        corner(ObjectAnimator.ofObject(ball, CENTER, (TypeConverter<PointF, PointF>) null, corner()), ball);
        final ObjectAnimator two = ObjectAnimator.ofPropertyValuesHolder(ball, PropertyValuesHolder.ofObject(CENTER, null, corner()),
                PropertyValuesHolder.ofObject("at", TEXT, corner()));
        at(two, ball, 0.5f, 100, 100);
        same(ball.at, "100.0 100.0");
        final ValueAnimator values = ValueAnimator.ofPropertyValuesHolder(PropertyValuesHolder.ofObject("point", null, corner()));
        go(values, 0.125f);
        same(values.getAnimatedValue("point"), new PointF(50, 0));
    }

    private static void converted() {
        final Ball ball = new Ball();
        go(ObjectAnimator.ofObject(ball, "at", TEXT, corner()), 0.5f);
        same(ball.at, "100.0 100.0");
        // One value only: from where it is.
        final Property<Ball, String> at = Property.of(Ball.class, String.class, "at");
        final TypeEvaluator<PointF> between = (t, a, b) -> new PointF(a.x + t * (b.x - a.x), a.y + t * (b.y - a.y));
        go(ObjectAnimator.ofObject(ball, at, TEXT, between, new PointF(200, 300)), 0.5f);
        same(ball.at, "150.0 200.0");
        same(TEXT.invert().convert("1 2"), new PointF(1, 2));
        same(TEXT.invert().convertBack(new PointF(1, 2)), "1.0 2.0");
        same(TEXT.invert().invert().convert(new PointF(1, 2)), "1.0 2.0");
    }

    private static void wrong() {
        final Ball ball = new Ball();
        fails(IllegalArgumentException.class, () -> ObjectAnimator.ofFloat(ball, "x", "y", new Path()));
        fails(IllegalArgumentException.class, () -> ObjectAnimator.ofFloat(ball, "x", "y", (Path) null));
        final Path point = new Path();
        point.moveTo(7, 8);
        at(ObjectAnimator.ofFloat(ball, "x", "y", point), ball, 0.5f, 7, 8);
    }

    private static void view(Activity activity) throws Exception {
        final CountDownLatch ended = new CountDownLatch(1);
        final View view = new View(activity);
        activity.runOnUiThread(() -> {
            final ObjectAnimator a = ObjectAnimator.ofFloat(view, View.TRANSLATION_X, View.TRANSLATION_Y, corner());
            a.addListener(new AnimatorListenerAdapter() {
                @Override
                public void onAnimationEnd(Animator animation) {
                    ended.countDown();
                }
            });
            a.setDuration(80).start();
        });
        same(ended.await(20, TimeUnit.SECONDS), true);
        same(view.getTranslationX() + " " + view.getTranslationY(), "100.0 300.0");
    }
}
