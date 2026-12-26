package axrb.test.platform;

import static axrb.test.platform.MainActivity.same;

import android.animation.FloatEvaluator;
import android.animation.ObjectAnimator;
import android.animation.PropertyValuesHolder;

/** Animations by name of classes and setters that are not public. */
final class HiddenSetters {
    private HiddenSetters() {}

    private static class Dial {
        float angle = 4;
        int ticks;
        Float size = 1f;

        public float getAngle() {
            return angle;
        }

        public void setAngle(float angle) {
            this.angle = angle;
        }

        public void setTicks(int ticks) {
            this.ticks = ticks;
        }

        public void setSize(Float size) {
            this.size = size;
        }
    }

    public static class Gauge {
        float level;
        int marks;
        float glow;

        private void setLevel(float level) {
            this.level = level;
        }

        void setMarks(int marks) {
            this.marks = marks;
        }

        protected void setGlow(float glow) {
            this.glow = glow;
        }

        /** Not a setter as Android wants it: it returns something. */
        private Gauge setNothing(float nothing) {
            level = -1;
            return this;
        }
    }

    private static final class Small extends Gauge {}

    private static void half(ObjectAnimator a) {
        a.setInterpolator(t -> t);
        a.setCurrentFraction(0.5f);
    }

    static void run() {
        final Dial dial = new Dial();
        half(ObjectAnimator.ofFloat(dial, "angle", 10, 20));
        same(dial.angle, 15f);
        half(ObjectAnimator.ofInt(dial, "ticks", 10, 20));
        same(dial.ticks, 15);
        half(ObjectAnimator.ofFloat(dial, "angle", 25));
        same(dial.angle, 20f);
        half(ObjectAnimator.ofObject(dial, "size", new FloatEvaluator(), 1f, 3f));
        same(dial.size, 2f);
        for (Gauge gauge : new Gauge[] {new Gauge(), new Small()}) {
            half(ObjectAnimator.ofPropertyValuesHolder(gauge, PropertyValuesHolder.ofFloat("level", 0, 1), PropertyValuesHolder.ofInt("marks", 0, 10), PropertyValuesHolder.ofFloat("glow", 2, 4)));
            same(gauge.level + " " + gauge.marks + " " + gauge.glow, "0.5 5 3.0");
            half(ObjectAnimator.ofFloat(gauge, "nothing", 0, 1));
            same(gauge.level, 0.5f);
        }
    }
}
