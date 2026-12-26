package axrb.test.platform;

import static axrb.test.platform.MainActivity.fails;
import static axrb.test.platform.MainActivity.same;

import android.animation.AnimatorInflater;
import android.app.Activity;
import android.graphics.Bitmap;
import android.graphics.drawable.Animatable2;
import android.graphics.drawable.AnimatedVectorDrawable;
import android.graphics.drawable.Drawable;
import android.view.InflateException;
import java.util.ArrayList;
import java.util.Arrays;
import java.util.List;
import java.util.concurrent.Callable;
import java.util.concurrent.FutureTask;

/** Vectors that move. */
final class MovingVectors {
    private MovingVectors() {}

    private static final String STILL = "0-20, -, -, ff00ff00", MOVED = "-, 30-70, 10-90, ff0000ff";

    static void run(Activity activity) throws Exception {
        final AnimatedVectorDrawable vector = (AnimatedVectorDrawable) activity.getDrawable(R.drawable.moving_animated);
        final AnimatedVectorDrawable copy = (AnimatedVectorDrawable) vector.getConstantState().newDrawable();
        once(activity, vector);
        // The other one has not moved, and neither has one that is copied now.
        same(picture(activity, copy), STILL);
        same(picture(activity, vector.getConstantState().newDrawable()), STILL);
        once(activity, copy);
        stopAndReset(activity, vector);
        forEver(activity);
        shapes(activity);
    }

    private static <T> T onMain(Activity activity, Callable<T> what) throws Exception {
        final FutureTask<T> task = new FutureTask<>(what);
        activity.runOnUiThread(task);
        return task.get();
    }

    /** Where the box is on two rows, the line, and the colour of the area. */
    private static String picture(Drawable vector) {
        final Bitmap b = Trims.draw(vector);
        final StringBuilder text = new StringBuilder();
        for (int y : new int[] {10, 30, 50}) text.append(Trims.row(b, y).isEmpty() ? "-" : Trims.row(b, y)).append(", ");
        return text.append(Integer.toHexString(b.getPixel(50, 90))).toString();
    }

    private static String picture(Activity activity, Drawable vector) throws Exception {
        return onMain(activity, () -> picture(vector));
    }

    private static final class Events extends Animatable2.AnimationCallback implements Drawable.Callback {
        final List<String> all = new ArrayList<>();
        int invalidated;

        @Override
        public void onAnimationStart(Drawable drawable) {
            all.add("start");
        }

        @Override
        public void onAnimationEnd(Drawable drawable) {
            all.add("end");
        }

        @Override
        public void invalidateDrawable(Drawable who) {
            invalidated++;
        }

        @Override
        public void scheduleDrawable(Drawable who, Runnable what, long when) {}

        @Override
        public void unscheduleDrawable(Drawable who, Runnable what) {}
    }

    /** The box goes to 40 and from there, not from its first place, to 30. */
    private static void finish(Activity activity, AnimatedVectorDrawable vector) throws Exception {
        boolean there = false;
        for (int i = 0; i < 1000 && onMain(activity, vector::isRunning); i++) {
            final String[] now = picture(activity, vector).split(", ");
            final String box = now[0].equals("-") ? now[1] : now[0];
            if (box.equals("-")) continue;
            final int left = Integer.parseInt(box.substring(0, box.indexOf('-')));
            there |= left >= 38;
            if (there) same(left >= 30, true);
            Thread.sleep(5);
        }
        same(onMain(activity, vector::isRunning), false);
    }

    private static void once(Activity activity, AnimatedVectorDrawable vector) throws Exception {
        final Events events = new Events();
        same(picture(activity, vector), STILL);
        vector.setCallback(events);
        vector.registerAnimationCallback(events);
        vector.registerAnimationCallback(events);
        for (int i = 1; i <= 2; i++) {
            final int times = i;
            onMain(activity, () -> {
                vector.start();
                same(vector.isRunning(), true);
                vector.start();
                // The second time everything starts from the beginning too, also what waits for its turn.
                same(picture(vector), STILL);
                // Every picture asks for the next one.
                final int before = events.invalidated;
                picture(vector);
                same(events.invalidated, before + 1);
                return null;
            });
            finish(activity, vector);
            same(picture(activity, vector), MOVED);
            same(events.all.toString(), times == 1 ? "[start, end]" : "[start, end, start, end]");
        }
        final int before = events.invalidated;
        picture(activity, vector);
        same(events.invalidated, before);
        same(vector.unregisterAnimationCallback(events), true);
        same(vector.unregisterAnimationCallback(events), false);
    }

    private static void stopAndReset(Activity activity, AnimatedVectorDrawable vector) throws Exception {
        final Events events = new Events();
        vector.registerAnimationCallback(events);
        onMain(activity, () -> {
            vector.reset();
            same(picture(vector), STILL);
            vector.start();
            vector.stop();
            same(vector.isRunning(), false);
            same(picture(vector), MOVED);
            vector.start();
            vector.reset();
            same(vector.isRunning(), false);
            same(picture(vector), STILL);
            vector.clearAnimationCallbacks();
            vector.start();
            vector.stop();
            return null;
        });
        same(events.all.toString(), "[start, end, start, end]");
    }

    /** Where the green area is in the first column, and how wide it is at its bottom. */
    private static int[] area(Activity activity, Drawable vector) throws Exception {
        final Bitmap b = onMain(activity, () -> Trims.draw(vector));
        int top = 0, right = 0;
        while (top < 100 && b.getPixel(2, top) != 0xFF00FF00) top++;
        while (right < 100 && b.getPixel(right, 98) == 0xFF00FF00) right++;
        return new int[] {top, right};
    }

    private static void shapes(Activity activity) throws Exception {
        final AnimatedVectorDrawable vector = (AnimatedVectorDrawable) activity.getDrawable(R.drawable.turning_animated);
        same(Arrays.toString(area(activity, vector)), "[80, 100]");
        onMain(activity, () -> {
            vector.start();
            return null;
        });
        boolean between = false;
        while (onMain(activity, vector::isRunning)) {
            final int[] now = area(activity, vector);
            // Both edges are equally far on their way, give or take a pixel.
            if (now[1] > 55 && now[1] < 95) {
                same(Math.abs((80 - now[0]) / 20f - (100 - now[1]) / 50f) < 0.12f, true);
                between = true;
            }
        }
        same(between, true);
        same(Arrays.toString(area(activity, vector)), "[70, 50]");
        fails(InflateException.class, () -> AnimatorInflater.loadAnimator(activity, R.animator.turn_wrong));
    }

    private static void forEver(Activity activity) throws Exception {
        final AnimatedVectorDrawable vector = (AnimatedVectorDrawable) activity.getDrawable(R.drawable.fading_animated);
        onMain(activity, () -> {
            vector.start();
            return null;
        });
        int least = 255;
        for (int i = 0; i < 1000 && least > 150; i++) {
            least = Math.min(least, onMain(activity, () -> Trims.draw(vector).getPixel(50, 90) >>> 24));
            Thread.sleep(5);
        }
        same(least <= 150, true);
        // It rests while it is not visible.
        final int hidden = onMain(activity, () -> {
            vector.setVisible(false, false);
            return Trims.draw(vector).getPixel(50, 90);
        });
        Thread.sleep(100);
        same(onMain(activity, () -> Trims.draw(vector).getPixel(50, 90)), hidden);
        same(onMain(activity, vector::isRunning), true);
        onMain(activity, () -> {
            vector.setVisible(true, false);
            return null;
        });
        boolean moved = false;
        for (int i = 0; i < 1000 && !moved; i++) {
            moved = onMain(activity, () -> Trims.draw(vector).getPixel(50, 90)) != hidden;
            Thread.sleep(5);
        }
        same(moved, true);
        onMain(activity, () -> {
            vector.stop();
            return null;
        });
        same(onMain(activity, vector::isRunning), false);
    }
}
