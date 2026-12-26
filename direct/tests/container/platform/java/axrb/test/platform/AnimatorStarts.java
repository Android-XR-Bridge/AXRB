package axrb.test.platform;

import static axrb.test.platform.MainActivity.same;

import android.animation.Animator;
import android.animation.AnimatorListenerAdapter;
import android.animation.ObjectAnimator;
import android.animation.TypeEvaluator;
import android.animation.ValueAnimator;
import android.app.Activity;
import android.graphics.PointF;
import android.view.View;
import android.view.animation.LinearInterpolator;
import java.util.ArrayList;
import java.util.List;
import java.util.concurrent.CountDownLatch;
import java.util.concurrent.TimeUnit;

/** Animators with an end value only start from where their target is. */
final class AnimatorStarts {
    private AnimatorStarts() {}

    public static final class Box {
        float width;
        int height = 100;
        PointF at = new PointF(2, 4);

        public void setWidth(float width) {
            this.width = width;
        }

        public int getHeight() {
            return height;
        }

        public void setHeight(int height) {
            this.height = height;
        }

        public PointF getAt() {
            return at;
        }

        public void setAt(PointF at) {
            this.at = at;
        }
    }

    static void run(Activity activity) throws Exception {
        views(activity);
        boxes();
        noTarget();
        pressed(activity);
    }

    private static <T extends ValueAnimator> T half(T a) {
        a.setInterpolator(new LinearInterpolator());
        a.setCurrentFraction(0.5f);
        return a;
    }

    private static View at(Activity activity, float x) {
        final View view = new View(activity);
        view.setTranslationX(x);
        return view;
    }

    private static void views(Activity activity) {
        final View first = at(activity, 0), second = at(activity, 50), third = at(activity, -100);
        final ObjectAnimator a = half(ObjectAnimator.ofFloat(first, View.TRANSLATION_X, 100));
        same(first.getTranslationX(), 50f);
        a.setTarget(second);
        half(a);
        same(second.getTranslationX(), 75f);
        final ObjectAnimator copy = a.clone();
        copy.setTarget(third);
        half(copy);
        same(third.getTranslationX(), 0f);
        // Given again, the same view is asked again too.
        first.setTranslationX(90);
        a.setTarget(null);
        a.setTarget(first);
        half(a);
        same(first.getTranslationX(), 95f);
        // By name.
        final ObjectAnimator named = half(ObjectAnimator.ofFloat(at(activity, 0), "translationX", 100));
        named.setTarget(third);
        half(named);
        same(third.getTranslationX(), 50f);
    }

    private static void boxes() {
        final Box box = new Box();
        final ObjectAnimator height = half(ObjectAnimator.ofInt(box, "height", 0));
        same(box.height, 50);
        final Box tall = new Box();
        tall.height = 1000;
        height.setTarget(tall);
        half(height);
        same(tall.height, 500);
        // Without a getter: from 0.
        half(ObjectAnimator.ofFloat(box, "width", 8));
        same(box.width, 4f);
        final TypeEvaluator<PointF> between = (t, a, b) -> new PointF(a.x + t * (b.x - a.x), a.y + t * (b.y - a.y));
        half(ObjectAnimator.ofObject(box, "at", between, new PointF(4, 0)));
        same(box.at, new PointF(3, 2));
    }

    private static void noTarget() {
        same(half(ValueAnimator.ofFloat(10)).getAnimatedValue(), 5f);
        same(half(ValueAnimator.ofInt(10)).getAnimatedValue(), 5);
    }

    /** Two animators that take turns, as in a button that rises when it is pressed and sinks again. */
    private static void pressed(Activity activity) throws Exception {
        final View view = at(activity, 0);
        final ObjectAnimator up = ObjectAnimator.ofFloat(null, "translationX", 100), down = ObjectAnimator.ofFloat(null, "translationX", 0);
        final List<Float> starts = new ArrayList<>();
        for (int i = 0; i < 4; i++) {
            final ObjectAnimator a = i % 2 == 0 ? up : down;
            final CountDownLatch end = new CountDownLatch(1);
            final int count = i;
            activity.runOnUiThread(() -> {
                view.setTranslationX(10 * count);
                a.setTarget(view);
                a.addUpdateListener(b -> {
                    if (starts.size() == count) starts.add((Float) b.getAnimatedValue());
                });
                a.addListener(new AnimatorListenerAdapter() {
                    @Override
                    public void onAnimationEnd(Animator animation) {
                        a.removeAllUpdateListeners();
                        a.removeAllListeners();
                        a.setTarget(null);
                        end.countDown();
                    }
                });
                a.setDuration(60);
                a.start();
            });
            same(end.await(20, TimeUnit.SECONDS), true);
            same(view.getTranslationX(), i % 2 == 0 ? 100f : 0f);
        }
        same(starts.toString(), "[0.0, 10.0, 20.0, 30.0]");
    }
}
