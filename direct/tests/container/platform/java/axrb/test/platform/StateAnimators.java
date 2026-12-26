package axrb.test.platform;

import static axrb.test.platform.MainActivity.same;

import android.animation.Animator;
import android.animation.AnimatorInflater;
import android.animation.ObjectAnimator;
import android.animation.StateListAnimator;
import android.app.Activity;
import android.view.View;
import android.view.ViewGroup;
import android.widget.FrameLayout;
import java.util.concurrent.Callable;
import java.util.concurrent.FutureTask;

/** Views that rise when they are pressed. */
final class StateAnimators {
    private static final int[] PRESSED = {android.R.attr.state_pressed};

    private StateAnimators() {}

    static void run(Activity activity) throws Exception {
        final FrameLayout root = new FrameLayout(activity);
        onMain(activity, () -> {
            activity.addContentView(root, new ViewGroup.LayoutParams(100, 100));
            return null;
        });
        try {
            fromXml(activity, root);
            fromCode(activity, root);
        } finally {
            onMain(activity, () -> {
                ((ViewGroup) root.getParent()).removeView(root);
                return null;
            });
        }
    }

    private static <T> T onMain(Activity activity, Callable<T> what) throws Exception {
        final FutureTask<T> task = new FutureTask<>(what);
        activity.runOnUiThread(task);
        return task.get();
    }

    private interface Value {
        float of();
    }

    /** Waits until it is there; how it gets there is checked with animators that do not move by themselves. */
    private static void becomes(Activity activity, float want, Value value) throws Exception {
        for (int i = 0; i < 1000 && onMain(activity, value::of) != want; i++) Thread.sleep(10);
        same(onMain(activity, value::of), want);
    }

    private static void fromXml(Activity activity, FrameLayout root) throws Exception {
        final float dp = activity.getResources().getDisplayMetrics().density;
        final View all = onMain(activity, () -> activity.getLayoutInflater().inflate(R.layout.lifting, root, false));
        final View view = all.findViewById(android.R.id.button1);
        same(view.getStateListAnimator() != null, true);
        same(all.findViewById(android.R.id.button2).getStateListAnimator(), null);
        onMain(activity, () -> {
            root.addView(all);
            return null;
        });
        becomes(activity, dp, view::getTranslationZ);
        becomes(activity, 2 * dp, view::getElevation);
        for (int i = 0; i < 2; i++) {
            set(activity, view, true);
            becomes(activity, 6 * dp, view::getTranslationZ);
            set(activity, view, false);
            becomes(activity, dp, view::getTranslationZ);
        }
        onMain(activity, () -> {
            view.setEnabled(false);
            return null;
        });
        becomes(activity, 0, view::getTranslationZ);
        // Straight there.
        same(onMain(activity, () -> {
            view.setEnabled(true);
            view.setPressed(true);
            all.jumpDrawablesToCurrentState();
            return view.getTranslationZ();
        }), 6 * dp);
        same(AnimatorInflater.loadStateListAnimator(activity, R.animator.lift) != AnimatorInflater.loadStateListAnimator(activity, R.animator.lift), true);
    }

    private static void set(Activity activity, View view, boolean pressed) throws Exception {
        onMain(activity, () -> {
            view.setPressed(pressed);
            return null;
        });
    }

    private static Animator to(float x) {
        return ObjectAnimator.ofFloat(null, "translationX", x).setDuration(60);
    }

    private static void fromCode(Activity activity, FrameLayout root) throws Exception {
        final StateListAnimator animator = new StateListAnimator();
        animator.addState(PRESSED, to(50));
        animator.addState(new int[0], to(10));
        final View first = new View(activity), second = new View(activity);
        onMain(activity, () -> {
            root.addView(first);
            root.addView(second);
            first.setStateListAnimator(animator);
            second.setStateListAnimator(animator.clone());
            return null;
        });
        same(first.getStateListAnimator(), animator);
        becomes(activity, 10, first::getTranslationX);
        becomes(activity, 10, second::getTranslationX);
        set(activity, first, true);
        becomes(activity, 50, first::getTranslationX);
        same(second.getTranslationX(), 10f);
        set(activity, second, true);
        becomes(activity, 50, second::getTranslationX);
        // Without it nothing moves any more, and it can go to another view.
        onMain(activity, () -> {
            first.setStateListAnimator(null);
            first.setPressed(false);
            second.setPressed(false);
            return null;
        });
        becomes(activity, 10, second::getTranslationX);
        same(first.getTranslationX(), 50f);
        same(onMain(activity, () -> {
            second.setStateListAnimator(animator);
            second.setPressed(true);
            second.jumpDrawablesToCurrentState();
            return second.getTranslationX();
        }), 50f);
    }
}
