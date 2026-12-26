package axrb.test.platform;

import static axrb.test.platform.MainActivity.same;

import android.content.Context;
import android.graphics.Bitmap;
import android.graphics.Canvas;
import android.widget.EdgeEffect;

/** EdgeEffect: a list pulled over its end, let go, and hit by a fling. */
final class Edges {
    private Edges() {}

    static void run(Context context) throws Exception {
        final EdgeEffect edge = new EdgeEffect(context);
        final Bitmap bitmap = Bitmap.createBitmap(400, 800, Bitmap.Config.ARGB_8888);
        final Canvas canvas = new Canvas(bitmap);
        same(edge.isFinished(), true);
        same(edge.draw(canvas), false);
        edge.setSize(400, 800);
        same(edge.getMaxHeight(), 800);
        edge.setColor(0xffff0000);
        same(edge.getColor(), 0xffff0000);

        // Pulled and back again: the last pull takes only what is left.
        same(edge.onPullDistance(-0.1f, 0.5f), 0f);
        same(edge.isFinished(), true);
        same(edge.onPullDistance(0.25f, 0.5f), 0.25f);
        same(edge.isFinished(), false);
        same(edge.getDistance(), 0.25f);
        same(edge.draw(canvas), true);
        final int middle = bitmap.getPixel(200, 2);
        same((middle >>> 24) > 20 && (middle >> 16 & 255) > 20 && (middle & 0xffff) == 0, true);
        same(bitmap.getPixel(200, 400), 0);
        same(edge.onPullDistance(-0.125f, 0.5f), -0.125f);
        same(edge.onPullDistance(-1, 0.5f), -0.125f);
        same(edge.getDistance(), 0f);
        same(edge.isFinished(), true);

        // Let go: it goes away by itself.
        edge.onPull(0.5f);
        edge.onPull(0.7f, 0.2f);
        same(edge.getDistance(), 1f);
        edge.onRelease();
        same(edge.isFinished(), false);
        ends(edge, canvas, 0);
        edge.onRelease();
        same(edge.isFinished(), true);

        // A fling: out and back.
        edge.onAbsorb(3000);
        ends(edge, canvas, 0.1f);
        edge.onAbsorb(-3000);
        ends(edge, canvas, 0);
        final EdgeEffect unsized = new EdgeEffect(context, null);
        unsized.onAbsorb(3000);
        ends(unsized, canvas, 0);
        edge.onPull(0.5f);
        edge.finish();
        same(edge.isFinished(), true);
        same(edge.getDistance(), 0f);
    }

    private static void ends(EdgeEffect edge, Canvas canvas, float reaches) throws Exception {
        final long start = System.nanoTime();
        float furthest = 0;
        int frames = 0;
        while (edge.draw(canvas)) {
            furthest = Math.max(furthest, edge.getDistance());
            if (System.nanoTime() - start > 5e9) throw new AssertionError("still shown after " + frames + " frames");
            Thread.sleep(5);
            frames++;
        }
        same(edge.isFinished(), true);
        same(edge.getDistance(), 0f);
        // A computer that stops for longer than the whole way sees none of it.
        if (frames > 20) same(furthest >= reaches, true);
    }
}
