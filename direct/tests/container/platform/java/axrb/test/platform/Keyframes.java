package axrb.test.platform;

import static axrb.test.platform.MainActivity.same;

import android.animation.Animator;
import android.animation.AnimatorListenerAdapter;
import android.animation.Keyframe;
import android.animation.ObjectAnimator;
import android.animation.PropertyValuesHolder;
import android.animation.TypeEvaluator;
import android.animation.ValueAnimator;
import android.app.Activity;
import android.graphics.PointF;
import android.util.Property;
import android.view.View;
import android.view.animation.AccelerateInterpolator;
import android.view.animation.LinearInterpolator;
import java.util.concurrent.CountDownLatch;
import java.util.concurrent.TimeUnit;

/** Animations with keyframes. */
final class Keyframes {
    private Keyframes() {}

    public static final class Lamp {
        float light = 40;
        int level = 7;
        PointF at = new PointF(1, 2);

        public void setLight(float light) {
            this.light = light;
        }

        public float getLight() {
            return light;
        }

        public void setLevel(int level) {
            this.level = level;
        }

        public int getLevel() {
            return level;
        }

        public void setAt(PointF at) {
            this.at = at;
        }

        public PointF getAt() {
            return at;
        }
    }

    private static final TypeEvaluator<PointF> BETWEEN = new TypeEvaluator<PointF>() {
        @Override
        public PointF evaluate(float t, PointF a, PointF b) {
            return new PointF(a.x + t * (b.x - a.x), a.y + t * (b.y - a.y));
        }
    };

    static void run(Activity activity) throws Exception {
        frames();
        light();
        level();
        fromTheTarget();
        objects();
        onAView(activity);
    }

    private static void frames() {
        final Keyframe f = Keyframe.ofFloat(0.25f, 3);
        same(f.getType() + " " + f.getFraction() + " " + f.getValue() + " " + f.hasValue() + " " + f.getInterpolator(), "float 0.25 3.0 true null");
        f.setValue(8);
        same(f.getValue(), 3f);
        f.setValue(8f);
        f.setInterpolator(new LinearInterpolator());
        final Keyframe other = f.clone();
        other.setFraction(0.5f);
        other.setValue(9f);
        same(f.getFraction() + " " + f.getValue() + " " + other.getFraction() + " " + other.getValue(), "0.25 8.0 0.5 9.0");
        same(other.getInterpolator(), f.getInterpolator());
        final Keyframe i = Keyframe.ofInt(1);
        same(i.getType() + " " + i.hasValue(), "int false");
        i.setValue(2.5f);
        same(i.hasValue(), false);
        i.setValue(2);
        same(i.hasValue() + " " + i.getValue(), "true 2");
        same(Keyframe.ofObject(0, "a").getType(), String.class);
        same(Keyframe.ofObject(0).getType(), Object.class);
    }

    private static String at(ValueAnimator a, float... times) {
        a.setInterpolator(new LinearInterpolator());
        final StringBuilder s = new StringBuilder();
        for (float t : times) {
            a.setCurrentFraction(t);
            s.append(a.getAnimatedValue()).append(' ');
        }
        return s.toString().trim();
    }

    private static void light() {
        final Lamp lamp = new Lamp();
        final Keyframe slow = Keyframe.ofFloat(1, 0);
        slow.setInterpolator(new AccelerateInterpolator());
        final PropertyValuesHolder p = PropertyValuesHolder.ofKeyframe("light", Keyframe.ofFloat(0, 0), Keyframe.ofFloat(0.25f, 100), Keyframe.ofFloat(0.5f, 100), slow);
        final ObjectAnimator a = ObjectAnimator.ofPropertyValuesHolder(lamp, p);
        same(at(a, 0, 0.125f, 0.25f, 0.4f, 0.75f, 1), "0.0 50.0 100.0 100.0 75.0 0.0");
        a.setCurrentFraction(0.125f);
        same(lamp.light, 50f);
        final Lamp second = new Lamp();
        final ObjectAnimator copy = a.clone();
        copy.setTarget(second);
        copy.setCurrentFraction(0.75f);
        same(second.light + " " + lamp.light, "75.0 50.0");
        // A jump: two at the same time.
        same(at(ValueAnimator.ofPropertyValuesHolder(PropertyValuesHolder.ofKeyframe("light", Keyframe.ofFloat(0, 1), Keyframe.ofFloat(0.5f, 1), Keyframe.ofFloat(0.5f, 5), Keyframe.ofFloat(1, 7))), 0.25f, 0.49f, 0.5f, 0.75f, 1), "1.0 1.0 5.0 6.0 7.0");
    }

    private static void level() {
        final Lamp lamp = new Lamp();
        final ObjectAnimator a = ObjectAnimator.ofPropertyValuesHolder(lamp, PropertyValuesHolder.ofKeyframe("level", Keyframe.ofInt(0, -5), Keyframe.ofInt(0.5f, -2), Keyframe.ofInt(1, 8)),
                PropertyValuesHolder.ofFloat("light", 0, 1));
        same(at(a, 0, 0.25f, 0.5f, 0.75f, 1), "-5 -4 -2 3 8");
        a.setCurrentFraction(0.75f);
        same(lamp.level + " " + lamp.light + " " + a.getAnimatedValue("light"), "3 0.75 0.75");
    }

    private static void fromTheTarget() {
        final Lamp lamp = new Lamp();
        final ObjectAnimator a = ObjectAnimator.ofPropertyValuesHolder(lamp, PropertyValuesHolder.ofKeyframe("light", Keyframe.ofFloat(0), Keyframe.ofFloat(0.5f, 100), Keyframe.ofFloat(1)));
        same(at(a, 0, 0.25f, 0.5f, 1), "40.0 70.0 100.0 40.0");
        // Another target is asked again.
        final Lamp second = new Lamp();
        second.light = 0;
        a.setTarget(second);
        same(at(a, 0, 0.25f, 0.5f, 1), "0.0 50.0 100.0 0.0");
    }

    private static void objects() {
        final Lamp lamp = new Lamp();
        final PropertyValuesHolder p = PropertyValuesHolder.ofKeyframe(Property.of(Lamp.class, PointF.class, "at"), Keyframe.ofObject(0), Keyframe.ofObject(0.5f, new PointF(11, 22)), Keyframe.ofObject(1, new PointF(0, 0)));
        p.setEvaluator(BETWEEN);
        final ObjectAnimator a = ObjectAnimator.ofPropertyValuesHolder(lamp, p);
        same(at(a, 0, 0.25f, 0.5f, 1), "PointF(1.0, 2.0) PointF(6.0, 12.0) PointF(11.0, 22.0) PointF(0.0, 0.0)");
        same(lamp.at, new PointF(0, 0));
        // Two only: they take the whole time.
        final PropertyValuesHolder two = PropertyValuesHolder.ofKeyframe("at", Keyframe.ofObject(0.2f, new PointF(0, 0)), Keyframe.ofObject(0.4f, new PointF(100, 0)));
        two.setEvaluator(BETWEEN);
        same(at(ObjectAnimator.ofPropertyValuesHolder(lamp, two), 0.25f, 0.75f), "PointF(25.0, 0.0) PointF(75.0, 0.0)");
    }

    private static void onAView(Activity activity) throws Exception {
        final View view = new View(activity);
        final CountDownLatch end = new CountDownLatch(1);
        final float[] most = new float[1];
        activity.runOnUiThread(() -> {
            final ObjectAnimator a = ObjectAnimator.ofPropertyValuesHolder(view, PropertyValuesHolder.ofKeyframe(View.ROTATION, Keyframe.ofFloat(0, 0), Keyframe.ofFloat(0.1f, 30), Keyframe.ofFloat(0.9f, 30), Keyframe.ofFloat(1, 5)));
            a.addUpdateListener(b -> most[0] = Math.max(most[0], view.getRotation()));
            a.addListener(new AnimatorListenerAdapter() {
                @Override
                public void onAnimationEnd(Animator animation) {
                    end.countDown();
                }
            });
            a.setDuration(400);
            a.start();
        });
        same(end.await(20, TimeUnit.SECONDS), true);
        same(view.getRotation(), 5f);
        same(most[0] > 20, true);
    }
}
