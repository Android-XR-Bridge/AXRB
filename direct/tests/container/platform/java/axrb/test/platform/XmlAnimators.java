package axrb.test.platform;

import static axrb.test.platform.MainActivity.fails;
import static axrb.test.platform.MainActivity.same;

import android.animation.Animator;
import android.animation.AnimatorInflater;
import android.animation.AnimatorListenerAdapter;
import android.animation.AnimatorSet;
import android.animation.ObjectAnimator;
import android.animation.ValueAnimator;
import android.app.Activity;
import android.content.res.Resources;
import android.view.InflateException;
import android.view.View;
import android.view.animation.AccelerateInterpolator;
import android.view.animation.LinearInterpolator;
import java.util.ArrayList;
import java.util.List;
import java.util.concurrent.CountDownLatch;
import java.util.concurrent.TimeUnit;

/** Animators from XML. */
final class XmlAnimators {
    private XmlAnimators() {}

    static void run(Activity activity) throws Exception {
        one(activity);
        values(activity);
        along(activity);
        frames(activity);
        wrong(activity);
        set(activity);
    }

    private static ValueAnimator load(Activity activity, int id) {
        final ValueAnimator a = (ValueAnimator) AnimatorInflater.loadAnimator(activity, id);
        a.setInterpolator(new LinearInterpolator());
        return a;
    }

    /** The target's values at these times. */
    private static String at(ValueAnimator a, View view, String property, float... times) throws Exception {
        final StringBuilder s = new StringBuilder();
        for (float t : times) {
            a.setCurrentFraction(t);
            s.append(View.class.getMethod(property).invoke(view)).append(' ');
        }
        return s.toString().trim();
    }

    private static void one(Activity activity) throws Exception {
        final ObjectAnimator turn = (ObjectAnimator) AnimatorInflater.loadAnimator(activity, R.animator.turn);
        same(turn.getPropertyName(), "rotation");
        same(turn.getDuration() + " " + turn.getStartDelay() + " " + turn.getRepeatCount() + " " + turn.getRepeatMode(), "200 50 3 " + ValueAnimator.REVERSE);
        same(turn.getInterpolator().getClass(), AccelerateInterpolator.class);
        final View view = new View(activity);
        turn.setTarget(view);
        same(at(turn, view, "getRotation", 0, 0.5f, 1), "0.0 22.5 90.0");
        // Every call gives a new one.
        same(AnimatorInflater.loadAnimator(activity, R.animator.turn) == turn, false);
        same(((ObjectAnimator) AnimatorInflater.loadAnimator(activity, R.animator.turn)).getTarget(), null);

        final float density = activity.getResources().getDisplayMetrics().density;
        view.setTranslationX(10 * density);
        final ValueAnimator to = load(activity, R.animator.only_to);
        same(to.getDuration() + " " + to.getStartDelay() + " " + to.getRepeatCount() + " " + to.getRepeatMode(), "300 0 0 " + ValueAnimator.RESTART);
        to.setTarget(view);
        same(at(to, view, "getTranslationX", 0, 0.5f, 1), 10 * density + " " + 20 * density + " " + 30 * density);
    }

    private static void values(Activity activity) {
        final ValueAnimator numbers = load(activity, R.animator.numbers);
        numbers.setCurrentFraction(0.5f);
        same(numbers.getAnimatedValue(), 8);
        final ValueAnimator colour = load(activity, R.animator.colour);
        colour.setCurrentFraction(0);
        same(colour.getAnimatedValue(), 0xff000000);
        colour.setCurrentFraction(0.5f);
        same(Integer.toHexString((Integer) colour.getAnimatedValue()), "ffbababa");
        colour.setCurrentFraction(1);
        same(colour.getAnimatedValue(), -1);
    }

    private static void along(Activity activity) throws Exception {
        final View view = new View(activity);
        final ValueAnimator both = load(activity, R.animator.along);
        both.setTarget(view);
        same(at(both, view, "getTranslationX", 0, 0.125f, 0.25f, 1), "0.0 50.0 100.0 100.0");
        same(at(both, view, "getTranslationY", 0, 0.25f, 0.5f, 1), "0.0 0.0 100.0 300.0");
        final ValueAnimator y = load(activity, R.animator.along_y);
        y.setTarget(view);
        same(at(y, view, "getScrollY", 0, 0.25f, 0.5f, 1), "0 0 100 300");
        fails(InflateException.class, () -> AnimatorInflater.loadAnimator(activity, R.animator.along_nothing));
    }

    private static void frames(Activity activity) throws Exception {
        final View view = new View(activity);
        view.setTranslationX(10);
        final ValueAnimator a = load(activity, R.animator.frames);
        a.setTarget(view);
        // Without times of their own the keyframes are at 0.25 and 0.5; the third has a pace of its own.
        same(at(a, view, "getAlpha", 0, 0.125f, 0.25f, 0.375f, 0.5f, 0.6f, 0.75f, 0.875f, 1), "0.0 0.25 0.5 0.625 1.0 1.0 1.0 0.5 0.0");
        // From where the view is and back.
        same(at(a, view, "getTranslationX", 0, 0.25f, 0.5f, 0.75f, 1), "10.0 30.0 50.0 30.0 10.0");
        a.setCurrentFraction(0.5f);
        same(Integer.toHexString((Integer) a.getAnimatedValue("backgroundColor")), "ffbababa");
        same(at(a, view, "getScrollX", 0, 0.25f, 1), "3 4 7");
    }

    private static void wrong(Activity activity) {
        fails(RuntimeException.class, () -> AnimatorInflater.loadAnimator(activity, R.animator.unknown));
        fails(Resources.NotFoundException.class, () -> AnimatorInflater.loadAnimator(activity, 0x7f7f7f7f));
    }

    private static void set(Activity activity) throws Exception {
        final AnimatorSet set = (AnimatorSet) AnimatorInflater.loadAnimator(activity, R.animator.dance);
        final List<Animator> children = set.getChildAnimations();
        same(children.size(), 3);
        same(((AnimatorSet) children.get(1)).getChildAnimations().size(), 2);
        same(children.get(2).getClass(), ValueAnimator.class);
        final View view = new View(activity);
        view.setTranslationX(5);
        set.setTarget(view);
        final List<String> events = new ArrayList<>();
        for (int i = 0; i < 3; i++) {
            final int number = i;
            children.get(i).addListener(new AnimatorListenerAdapter() {
                @Override
                public void onAnimationStart(Animator animation) {
                    events.add("start " + number + " at " + view.getTranslationX());
                }

                @Override
                public void onAnimationEnd(Animator animation) {
                    events.add("end " + number + " at " + view.getTranslationX());
                }
            });
        }
        final CountDownLatch end = new CountDownLatch(1);
        activity.runOnUiThread(() -> {
            set.addListener(new AnimatorListenerAdapter() {
                @Override
                public void onAnimationEnd(Animator animation) {
                    end.countDown();
                }
            });
            set.start();
        });
        same(end.await(20, TimeUnit.SECONDS), true);
        same(events.toString(), "[start 0 at 5.0, end 0 at 20.0, start 1 at 20.0, end 1 at 0.0, start 2 at 0.0, end 2 at 0.0]");
        same(view.getTranslationX() + " " + view.getTranslationY(), "0.0 10.0");
    }
}
