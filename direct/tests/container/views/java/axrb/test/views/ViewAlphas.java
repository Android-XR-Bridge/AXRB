package axrb.test.views;

import android.content.Context;
import android.graphics.Bitmap;
import android.graphics.Canvas;
import android.graphics.Outline;
import android.graphics.Paint;
import android.graphics.PorterDuff;
import android.graphics.PorterDuffXfermode;
import android.view.Gravity;
import android.view.View;
import android.view.ViewOutlineProvider;
import android.view.animation.AlphaAnimation;
import android.widget.FrameLayout;
import android.widget.ImageView;
import android.widget.TextView;

/** Half-transparent views: the alpha belongs to all of the view, so that what lies below in it does not show through what lies above. */
final class ViewAlphas extends Checks {
    private static final int SIZE = 24, BACK = 0xff2060c0, RED = 0xffff0000, GREEN = 0xff00ff00, BLUE = 0xff0000ff;
    private static final float HALF = 128 / 255f;

    private interface Draw {
        void on(Canvas canvas);
    }

    private final Context mContext;

    private ViewAlphas(Context context) {
        mContext = context;
    }

    static void report(Context context) {
        final ViewAlphas v = new ViewAlphas(context);
        if (!"0".equals(System.getenv("AXRB_DIRECT_BLEND"))) {
            v.groups();
            v.kinds();
            v.contents();
        } else {
            final FrameLayout box = v.box(HALF, v.view(4, 4, 20, 20, 1, c -> c.drawColor(RED)), v.view(8, 8, 24, 24, 1, c -> c.drawColor(GREEN)));
            v.part("off", () -> v.pixels(v.show(box), 6, 6, mix(BACK, RED), 12, 12, mix(mix(BACK, RED), GREEN)));
        }
        v.report("view_alphas");
    }

    // --- building and looking ---------------------------------------------------------------

    private static int mix(int below, int above) {
        return mix(below, above, HALF);
    }

    private static int mix(int below, int above, float alpha) {
        int out = 0xff;
        for (int shift = 16; shift >= 0; shift -= 8) out = out << 8 | Math.round((above >> shift & 255) * alpha + (below >> shift & 255) * (1 - alpha));
        return out;
    }

    /** At this place in the FrameLayout it is added to. */
    private static <V extends View> V place(V v, int l, int t, int r, int b, float alpha) {
        final FrameLayout.LayoutParams p = new FrameLayout.LayoutParams(r - l, b - t, Gravity.TOP | Gravity.LEFT);
        p.leftMargin = l;
        p.topMargin = t;
        v.setLayoutParams(p);
        v.setAlpha(alpha);
        return v;
    }

    private View view(int l, int t, int r, int b, float alpha, Draw draw) {
        return place(new View(mContext) {
            @Override
            protected void onDraw(Canvas canvas) {
                draw.on(canvas);
            }
        }, l, t, r, b, alpha);
    }

    private FrameLayout box(float alpha, View... children) {
        final FrameLayout box = new FrameLayout(mContext);
        for (View child : children) box.addView(child);
        return place(box, 0, 0, SIZE, SIZE, alpha);
    }

    /** The views on a window of their own colour. The second drawing counts: the first one may find out how a view draws. */
    private Bitmap show(View... views) {
        final FrameLayout root = box(1, views);
        root.measure(View.MeasureSpec.makeMeasureSpec(SIZE, View.MeasureSpec.EXACTLY), View.MeasureSpec.makeMeasureSpec(SIZE, View.MeasureSpec.EXACTLY));
        root.layout(0, 0, SIZE, SIZE);
        final Bitmap b = Bitmap.createBitmap(SIZE, SIZE, Bitmap.Config.ARGB_8888);
        for (int frame = 0; frame < 2; frame++) {
            b.eraseColor(BACK);
            root.draw(new Canvas(b));
        }
        root.removeAllViews();
        return b;
    }

    /** Three numbers for each pixel: x, y, colour. */
    private void pixels(Bitmap b, int... expected) {
        for (int i = 0; i < expected.length; i += 3) {
            final int got = b.getPixel(expected[i], expected[i + 1]), want = expected[i + 2];
            for (int shift = 0; shift < 32; shift += 8) {
                if (Math.abs((got >> shift & 255) - (want >> shift & 255)) <= 2) continue;
                same("at " + expected[i] + "," + expected[i + 1], Integer.toHexString(want), Integer.toHexString(got));
                break;
            }
        }
    }

    // --- the checks ------------------------------------------------------------------------------

    private void groups() {
        final Draw red = c -> c.drawColor(RED), green = c -> c.drawColor(GREEN), blue = c -> c.drawColor(BLUE);
        part("children that overlap", () -> pixels(show(box(HALF, view(4, 4, 16, 16, 1, red), view(8, 8, 24, 24, 1, green))),
                2, 2, BACK, 6, 6, mix(BACK, RED), 12, 12, mix(BACK, GREEN), 20, 20, mix(BACK, GREEN)));
        // Each of them is as a whole, not both together.
        part("neighbours", () -> pixels(show(view(4, 4, 16, 16, HALF, red), view(8, 8, 24, 24, HALF, green)),
                6, 6, mix(BACK, RED), 12, 12, mix(mix(BACK, RED), GREEN), 20, 20, mix(BACK, GREEN)));
        part("neighbours of the same place", () -> pixels(show(view(4, 4, 16, 16, HALF, red), view(4, 4, 16, 16, HALF, green)), 6, 6, mix(mix(BACK, RED), GREEN)));
        part("with an empty one between", () -> pixels(show(view(4, 4, 16, 16, HALF, red), view(4, 4, 16, 16, HALF, c -> { }), view(4, 4, 16, 16, HALF, green)),
                6, 6, mix(mix(BACK, RED), GREEN)));
        part("one in the other", () -> pixels(show(box(HALF, view(4, 4, 16, 16, 1, red), box(HALF, view(8, 8, 24, 24, 1, green), view(10, 10, 24, 24, 1, blue)))),
                6, 6, mix(BACK, RED), 9, 9, mix(BACK, mix(RED, GREEN)), 12, 12, mix(BACK, mix(RED, BLUE)), 20, 20, mix(BACK, BLUE, HALF * HALF)));
        part("after a half-transparent one", () -> pixels(show(view(4, 4, 16, 16, HALF, red), view(8, 8, 24, 24, 1, green)), 6, 6, mix(BACK, RED), 12, 12, GREEN));
        part("the alpha of a transition and of an animation", () -> {
            final FrameLayout one = box(1, view(4, 4, 16, 16, 1, red), view(4, 4, 24, 24, 1, green));
            one.setTransitionAlpha(HALF);
            pixels(show(one), 6, 6, mix(BACK, GREEN));
            final FrameLayout two = box(1, view(4, 4, 16, 16, 1, red), view(4, 4, 24, 24, 1, green));
            final AlphaAnimation fade = new AlphaAnimation(HALF, HALF);
            fade.setDuration(100000);
            two.startAnimation(fade);
            pixels(show(two), 6, 6, mix(BACK, GREEN));
        });
    }

    /** What Android tells apart by hasOverlappingRendering(). */
    private void kinds() {
        final Draw both = c -> {
            c.drawColor(RED);
            c.drawColor(GREEN);
        };
        part("a view", () -> pixels(show(view(4, 4, 16, 16, HALF, both)), 6, 6, mix(BACK, GREEN)));
        part("one that has nothing that overlaps", () -> pixels(show(place(new View(mContext) {
            @Override
            protected void onDraw(Canvas canvas) {
                both.on(canvas);
            }

            @Override
            public boolean hasOverlappingRendering() {
                return false;
            }
        }, 4, 4, 16, 16, HALF)), 6, 6, mix(mix(BACK, RED), GREEN)));
        part("a view in one that has nothing that overlaps", () -> {
            final FrameLayout parts = place(new FrameLayout(mContext) {
                @Override
                public boolean hasOverlappingRendering() {
                    return false;
                }
            }, 0, 0, SIZE, SIZE, HALF);
            parts.addView(view(4, 4, 16, 16, HALF, both));
            pixels(show(parts), 6, 6, mix(BACK, GREEN, HALF * HALF));
        });
        part("text and pictures", () -> {
            final TextView text = new TextView(mContext);
            final ImageView image = new ImageView(mContext);
            same("text", false, text.hasOverlappingRendering());
            same("picture", false, image.hasOverlappingRendering());
            text.setBackgroundColor(RED);
            image.setBackgroundColor(RED);
            same("text with a background", true, text.hasOverlappingRendering());
            same("picture with a background", true, image.hasOverlappingRendering());
            image.setImageDrawable(new android.graphics.drawable.ColorDrawable(GREEN));
            pixels(show(place(image, 4, 4, 16, 16, HALF)), 6, 6, mix(BACK, GREEN));
        });
    }

    private void contents() {
        part("children outside of it", () -> {
            final FrameLayout small = place(new FrameLayout(mContext), 6, 6, 14, 14, HALF);
            final View large = view(-4, -4, 20, 20, 1, c -> c.drawColor(RED));
            small.addView(large);
            small.setClipChildren(false);
            final FrameLayout around = box(1, small);
            around.setClipChildren(false);
            final Bitmap b = show(around);
            pixels(b, 4, 4, BACK, 8, 8, mix(BACK, RED), 15, 15, BACK);
        });
        part("scrolled", () -> {
            final View v = view(4, 4, 16, 16, HALF, c -> {
                c.drawRect(0, 0, 30, 30, paint(RED, null));
                c.drawRect(6, 6, 30, 30, paint(GREEN, null));
            });
            v.scrollTo(3, 3);
            pixels(show(v), 3, 3, BACK, 5, 5, mix(BACK, RED), 8, 8, mix(BACK, GREEN), 15, 15, mix(BACK, GREEN), 17, 17, BACK);
        });
        if (!"0".equals(System.getenv("AXRB_DIRECT_CLIP_PATHS"))) part("within its outline", () -> {
            final FrameLayout v = box(HALF, view(0, 0, 24, 24, 1, c -> c.drawColor(RED)), view(0, 0, 24, 24, 1, c -> c.drawColor(GREEN)));
            v.setOutlineProvider(new ViewOutlineProvider() {
                @Override
                public void getOutline(View view, Outline outline) {
                    outline.setRoundRect(0, 0, 24, 24, 12);
                }
            });
            v.setClipToOutline(true);
            pixels(show(v), 1, 1, BACK, 12, 12, mix(BACK, GREEN));
        });
        part("a layer in it", () -> pixels(show(view(4, 4, 16, 16, HALF, c -> {
            c.drawColor(RED);
            c.saveLayerAlpha(0, 0, 12, 12, 128);
            c.drawColor(BLUE);
            c.drawColor(GREEN);
            c.restore();
        })), 6, 6, mix(BACK, mix(RED, GREEN))));
        part("in a layer", () -> {
            final FrameLayout layer = place(new FrameLayout(mContext), 3, 5, 21, 21, 1);
            layer.addView(view(4, 4, 24, 24, HALF, c -> {
                c.drawColor(RED);
                c.drawColor(GREEN);
            }));
            layer.setBackgroundColor(BLUE);
            layer.setLayerType(View.LAYER_TYPE_HARDWARE, new Paint());
            pixels(show(layer), 2, 6, BACK, 6, 8, BLUE, 8, 10, mix(BLUE, GREEN), 20, 20, mix(BLUE, GREEN));
        });
        part("a hole in it", () -> pixels(show(view(4, 4, 16, 16, HALF, c -> {
            c.drawColor(RED);
            c.drawColor(GREEN);
            c.drawRect(4, 4, 8, 8, paint(0, PorterDuff.Mode.CLEAR));
        })), 6, 6, mix(BACK, GREEN), 10, 10, BACK));
        part("the hole of a SurfaceView", () -> pixels(show(view(4, 4, 16, 16, HALF, c -> {
            c.drawColor(RED);
            c.clipRect(4, 4, 8, 8);
            try {
                Canvas.class.getMethod("punchHole").invoke(c);
            } catch (ReflectiveOperationException e) {
                throw new AssertionError(e);
            }
        })), 6, 6, mix(BACK, RED), 10, 10, 0));
    }

    private static Paint paint(int color, PorterDuff.Mode mode) {
        final Paint paint = new Paint();
        paint.setColor(color);
        if (mode != null) paint.setXfermode(new PorterDuffXfermode(mode));
        return paint;
    }
}
