package axrb.test.platform;

import static axrb.test.platform.MainActivity.same;

import android.app.Activity;
import android.content.Context;
import android.graphics.Bitmap;
import android.graphics.Canvas;
import android.graphics.Color;
import android.graphics.PorterDuff;
import android.graphics.drawable.Animatable;
import android.graphics.drawable.AnimationDrawable;
import android.graphics.drawable.ClipDrawable;
import android.graphics.drawable.ColorDrawable;
import android.graphics.drawable.LayerDrawable;
import android.view.Gravity;
import android.view.View;
import android.view.ViewGroup;
import android.widget.FrameLayout;
import android.widget.ProgressBar;
import java.util.concurrent.Callable;
import java.util.concurrent.ExecutionException;
import java.util.concurrent.FutureTask;

/** A ProgressBar with drawables of its own: they show the progress, and move while the bar is seen. */
final class ProgressBars {
    private ProgressBars() {}

    static void run(Activity activity) throws Exception {
        onMain(activity, () -> {
            plain(activity);
            filling(activity);
            invalidating(activity);
            return null;
        });
        moving(activity);
    }

    private static <T> T onMain(Activity activity, Callable<T> what) throws Exception {
        final FutureTask<T> task = new FutureTask<>(what);
        activity.runOnUiThread(task);
        try {
            return task.get();
        } catch (ExecutionException e) {
            if (e.getCause() instanceof AssertionError) throw (AssertionError) e.getCause();
            throw e;
        }
    }

    private static void until(Activity activity, Callable<Boolean> what) throws Exception {
        for (int i = 0; i < 600; i++) {
            if (onMain(activity, what)) return;
            Thread.sleep(5);
        }
        throw new AssertionError("did not happen");
    }

    private static Bitmap draw(View view, int width, int height) {
        view.measure(View.MeasureSpec.makeMeasureSpec(width, View.MeasureSpec.EXACTLY), View.MeasureSpec.makeMeasureSpec(height, View.MeasureSpec.EXACTLY));
        view.layout(0, 0, width, height);
        final Bitmap b = Bitmap.createBitmap(width, height, Bitmap.Config.ARGB_8888);
        view.draw(new Canvas(b));
        return b;
    }

    /** The colours of a row, each with its last pixel. */
    private static String row(Bitmap b, int y) {
        final StringBuilder text = new StringBuilder();
        for (int x = 0; x < b.getWidth(); x++) {
            if (x + 1 == b.getWidth() || b.getPixel(x, y) != b.getPixel(x + 1, y)) text.append(Integer.toHexString(b.getPixel(x, y))).append(' ').append(x).append(' ');
        }
        return text.toString().trim();
    }

    /** Without a drawable of the app: the usual look, and a drawable to colour. */
    private static void plain(Context context) {
        final ProgressBar bar = new ProgressBar(context, null, android.R.attr.progressBarStyleHorizontal);
        bar.setProgress(30);
        final Bitmap before = draw(bar, 100, 16);
        same(Color.alpha(before.getPixel(10, 8)), 255);
        same(Color.alpha(before.getPixel(60, 8)), 0x42);
        same(before.getPixel(60, 2), 0);
        final LayerDrawable layers = (LayerDrawable) bar.getProgressDrawable();
        layers.findDrawableByLayerId(android.R.id.progress).setColorFilter(Color.RED, PorterDuff.Mode.SRC_IN);
        final Bitmap after = draw(bar, 100, 16);
        same(after.getPixel(10, 8), Color.RED);
        same(after.getPixel(60, 8) == Color.RED, false);

        final ProgressBar ring = new ProgressBar(context);
        same(coloured(draw(ring, 48, 48), 0) > 20, true);
        ring.getIndeterminateDrawable().setColorFilter(Color.RED, PorterDuff.Mode.SRC_IN);
        final Bitmap red = draw(ring, 48, 48);
        same(coloured(red, Color.RED) > 100, true);
        same(ring.getCurrentDrawable(), ring.getIndeterminateDrawable());
    }

    private static int coloured(Bitmap b, int colour) {
        int n = 0;
        for (int i = 0; i < b.getWidth() * b.getHeight(); i++) {
            final int pixel = b.getPixel(i % b.getWidth(), i / b.getWidth());
            if (colour == 0 ? pixel != 0 : pixel == colour) n++;
        }
        return n;
    }

    private static void filling(Activity activity) {
        final ProgressBar bar = (ProgressBar) ((ViewGroup) activity.getLayoutInflater().inflate(R.layout.bars, null)).getChildAt(0);
        same(row(draw(bar, 100, 20), 1), "ffff0000 49 ff00ff00 99");
        bar.setProgress(10);
        bar.setSecondaryProgress(40);
        same(row(draw(bar, 100, 20), 1), "ffff0000 19 ff0000ff 79 ff00ff00 99");
        bar.setMax(20);
        same(row(draw(bar, 100, 20), 1), "ffff0000 49 ff0000ff 99");
        bar.setPadding(10, 0, 20, 0);
        same(row(draw(bar, 130, 20), 1), "0 9 ffff0000 59 ff0000ff 109 0 129");
        bar.setPadding(0, 0, 0, 0);

        // Without layers the whole drawable shows the progress.
        final ClipDrawable whole = new ClipDrawable(new ColorDrawable(Color.BLUE), Gravity.LEFT, ClipDrawable.HORIZONTAL);
        bar.setSecondaryProgress(0);
        bar.setProgressDrawable(whole);
        same(bar.getProgressDrawable(), whole);
        same(whole.getLevel(), 5000);
        bar.setProgress(5);
        same(row(draw(bar, 100, 20), 1), "ff0000ff 24 0 99");
        bar.setProgressDrawable(null);
        same(row(draw(bar, 100, 20), 1), "0 99");

        final ProgressBar frames = (ProgressBar) ((ViewGroup) activity.getLayoutInflater().inflate(R.layout.bars, null)).getChildAt(1);
        frames.measure(0, 0);
        same(frames.getMeasuredWidth() + "x" + frames.getMeasuredHeight(), "20x20");
        same(row(draw(frames, 40, 20), 1), "ffff0000 39");
    }

    /** Progress bars of libraries invalidate their drawable when they are invalidated. */
    private static void invalidating(Context context) {
        final int[] calls = {0};
        final ProgressBar bar = new ProgressBar(context) {
            @Override
            public void invalidate() {
                calls[0]++;
                super.invalidate();
                if (getCurrentDrawable() != null) getCurrentDrawable().invalidateSelf();
            }
        };
        bar.setIndeterminateDrawable(new ColorDrawable(Color.RED));
        bar.invalidate();
        same(calls[0] > 0 && calls[0] < 10, true);
    }

    private static final class Mover extends ColorDrawable implements Animatable {
        boolean running;

        @Override
        public void start() {
            running = true;
        }

        @Override
        public void stop() {
            running = false;
        }

        @Override
        public boolean isRunning() {
            return running;
        }
    }

    private static void moving(Activity activity) throws Exception {
        final Mover mover = new Mover();
        final ColorDrawable turning = new ColorDrawable(Color.RED);
        final FrameLayout parent = onMain(activity, () -> (FrameLayout) activity.getLayoutInflater().inflate(R.layout.bars, null));
        final ProgressBar filling = (ProgressBar) parent.getChildAt(0), frames = (ProgressBar) parent.getChildAt(1);
        final ProgressBar own = onMain(activity, () -> new ProgressBar(activity)), levels = onMain(activity, () -> new ProgressBar(activity));
        final AnimationDrawable animation = (AnimationDrawable) frames.getIndeterminateDrawable();
        onMain(activity, () -> {
            own.setIndeterminateDrawable(mover);
            levels.setIndeterminateDrawable(turning);
            parent.addView(own, 20, 20);
            parent.addView(levels, 20, 20);
            same(mover.running || animation.isRunning(), false);
            activity.addContentView(parent, new ViewGroup.LayoutParams(100, 100));
            return null;
        });
        until(activity, () -> mover.running && animation.isRunning());
        final Object frame = onMain(activity, animation::getCurrent);
        final int level = onMain(activity, turning::getLevel);
        until(activity, () -> animation.getCurrent() != frame);
        until(activity, () -> turning.getLevel() != level);

        for (View hidden : new View[] {own, parent}) {
            onMain(activity, () -> {
                hidden.setVisibility(View.INVISIBLE);
                return null;
            });
            same(mover.running, false);
            same(animation.isRunning(), hidden == own);
            onMain(activity, () -> {
                hidden.setVisibility(View.VISIBLE);
                return null;
            });
            until(activity, () -> mover.running && animation.isRunning());
        }

        // Another drawable takes over, and the old one rests.
        final Mover second = new Mover();
        onMain(activity, () -> {
            own.setIndeterminateDrawable(second);
            return null;
        });
        until(activity, () -> second.running);
        same(mover.running, false);

        // The progress may come from any thread.
        filling.setProgress(50);
        final LayerDrawable layers = (LayerDrawable) filling.getProgressDrawable();
        until(activity, () -> layers.findDrawableByLayerId(android.R.id.progress).getLevel() == 10000);

        onMain(activity, () -> {
            ((ViewGroup) parent.getParent()).removeView(parent);
            return null;
        });
        same(second.running || animation.isRunning(), false);
        final int last = onMain(activity, turning::getLevel);
        Thread.sleep(50);
        same(onMain(activity, turning::getLevel), last);
    }
}
