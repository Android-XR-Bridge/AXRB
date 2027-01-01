package axrb.test.views;

import android.app.Activity;
import android.graphics.Bitmap;
import android.graphics.BitmapFactory;
import android.graphics.BitmapShader;
import android.graphics.Canvas;
import android.graphics.Color;
import android.graphics.LightingColorFilter;
import android.graphics.Outline;
import android.graphics.Paint;
import android.graphics.Path;
import android.graphics.PixelFormat;
import android.graphics.PorterDuff;
import android.graphics.PorterDuffXfermode;
import android.graphics.RectF;
import android.graphics.Shader;
import android.os.Bundle;
import android.view.Choreographer;
import android.view.Gravity;
import android.view.View;
import android.view.ViewOutlineProvider;
import android.view.WindowManager;
import android.widget.FrameLayout;
import java.io.ByteArrayOutputStream;
import java.nio.ByteBuffer;
import java.nio.IntBuffer;
import java.util.Arrays;

/**
 * Views of which some change from frame to frame, with transfer modes, layers, clip paths and bitmaps that are drawn into between two frames
 * and within one. The runtime checks each frame against one that is drawn as a whole (AXRB_DIRECT_REDRAW=check).
 */
public class RedrawActivity extends Activity implements Choreographer.FrameCallback {
    private static final int FRAMES = 120, CHANGES = 10;

    private int mFrame;
    private final Bitmap mPicture = Bitmap.createBitmap(64, 64, Bitmap.Config.ARGB_8888);
    private final Bitmap mTile = Bitmap.createBitmap(16, 16, Bitmap.Config.ARGB_8888);
    private byte[] mPng;
    private final Paint mLayerPaint = new Paint();
    private View mLayered, mWindow;

    private static Paint with(PorterDuff.Mode mode, int color) {
        final Paint paint = new Paint(Paint.ANTI_ALIAS_FLAG);
        paint.setColor(color);
        if (mode != null) paint.setXfermode(new PorterDuffXfermode(mode));
        return paint;
    }

    private void change(Bitmap b, int way) {
        final int color = 0xff000000 | mFrame * 0x70301;
        final int[] pixels = new int[1600];
        Arrays.fill(pixels, color);
        switch (way) {
            case 1: b.eraseColor(color); break;
            case 2: new Canvas(b).drawCircle(20, 20, 15, with(PorterDuff.Mode.CLEAR, 0)); break;
            case 3: b.setPixel(3, 3, color); break;
            case 4: b.setPixels(pixels, 0, 40, 0, 0, 40, 20); break;
            case 5: b.copyPixelsFromBuffer(IntBuffer.wrap(pixels)); break;
            case 6: b.copyPixelsFromBuffer(ByteBuffer.allocateDirect(6400)); break;
            case 7: MainActivity.fillBitmap(b, color); break;
            case 8:
                b.reconfigure(20, 30, Bitmap.Config.ARGB_8888);
                b.eraseColor(color);
                break;
            case 9: {
                final BitmapFactory.Options options = new BitmapFactory.Options();
                options.inMutable = true;
                options.inBitmap = b;
                BitmapFactory.decodeByteArray(mPng, 0, mPng.length, options);
                break;
            }
            case 10: b.setHasAlpha(false); break;
        }
    }

    private interface Drawing {
        void draw(Canvas canvas);
    }

    private View add(FrameLayout root, int x, int y, Drawing drawing) {
        final View view = view(drawing);
        final FrameLayout.LayoutParams p = new FrameLayout.LayoutParams(120, 100, Gravity.TOP | Gravity.LEFT);
        p.leftMargin = x;
        p.topMargin = y;
        root.addView(view, p);
        return view;
    }

    private View view(Drawing drawing) {
        return new View(this) {
            @Override
            protected void onDraw(Canvas canvas) {
                drawing.draw(canvas);
            }
        };
    }

    @Override
    protected void onCreate(Bundle state) {
        super.onCreate(state);
        final FrameLayout root = new FrameLayout(this);
        root.setBackgroundColor(Color.WHITE);
        mPicture.eraseColor(0xff808080);
        mTile.eraseColor(0xff00a0a0);
        final ByteArrayOutputStream png = new ByteArrayOutputStream();
        mPicture.setPixels(new int[] {0xff00ff00, 0x80ff00ff}, 0, 1, 7, 7, 1, 2);
        Bitmap.createBitmap(mPicture, 0, 0, 40, 40).compress(Bitmap.CompressFormat.PNG, 100, png);
        mPng = png.toByteArray();
        // A hole in the window that moves every fourth frame.
        add(root, 10, 10, canvas -> {
            canvas.drawColor(0xff2040c0);
            canvas.drawCircle(20 + mFrame / 4 * 3, 50, 15, with(PorterDuff.Mode.CLEAR, 0));
        });
        // Colours that mix with what lies below.
        add(root, 140, 10, canvas -> {
            canvas.drawCircle(60, 50, 40, with(null, 0xffe08000));
            canvas.drawRect(mFrame / 5 * 4, 20, mFrame / 5 * 4 + 30, 80, with(PorterDuff.Mode.MULTIPLY, 0xff80ff80));
            canvas.drawCircle(60, 30 + mFrame / 6, 12, with(PorterDuff.Mode.SRC_ATOP, 0x8000ff00));
            canvas.drawRect(0, 90, 120, 100, with(PorterDuff.Mode.XOR, 0x60ff0000));
        });
        // A bitmap that is drawn into between two frames.
        add(root, 270, 10, canvas -> canvas.drawBitmap(mPicture, 10, 10, null));
        // The same as a shader, larger.
        add(root, 400, 10, canvas -> {
            final Paint paint = with(null, 0xff000000);
            paint.setShader(new BitmapShader(mTile, Shader.TileMode.REPEAT, Shader.TileMode.MIRROR));
            canvas.drawCircle(60, 50, 45, paint);
        });
        // One that is drawn twice in a frame, and changes in between in every way there is.
        add(root, 530, 10, canvas -> {
            if (mFrame % 30 < 30 - CHANGES && mFrame != FRAMES) return;
            final Bitmap b = Bitmap.createBitmap(40, 40, Bitmap.Config.ARGB_8888);
            b.eraseColor(0xffff0000 + mFrame);
            b.setPixels(new int[400], 0, 40, 0, 25, 40, 10);  // see-through
            canvas.drawBitmap(b, 5, 5, null);
            change(b, mFrame == FRAMES ? CHANGES : 30 - mFrame % 30);
            canvas.drawBitmap(b, 50, 5, null);
            b.recycle();
            canvas.drawCircle(25, 70, 10, with(PorterDuff.Mode.DST_OUT, 0xff000000));
        });
        // Something that moves in a card with round corners, and a circle that grows.
        final Path card = new Path(), circle = new Path();
        card.addRoundRect(5, 5, 115, 95, 18, 18, Path.Direction.CW);
        add(root, 140, 120, canvas -> {
            canvas.clipPath(card);
            canvas.drawColor(0xff406080);
            canvas.drawRect(mFrame, 0, mFrame + 9, 100, with(null, 0xffffc000));
        });
        add(root, 400, 120, canvas -> {
            circle.reset();
            circle.addCircle(60, 50, 20 + mFrame / 8, Path.Direction.CW);
            canvas.clipOutPath(circle);
            canvas.drawColor(0xffa04060);
        });
        // The same path twice in a row, and every fifth frame with something between that lies elsewhere.
        add(root, 270, 120, canvas -> {
            for (int i = 0; i < 2; i++) {
                canvas.save();
                canvas.clipPath(card);
                canvas.drawColor(i == 0 ? 0xffff0000 : 0xff0000ff);
                canvas.drawRect(50, 40, 60, 50, with(null, 0xff000000 | mFrame / 9 * 0x1050));
                canvas.restore();
                if (i == 0 && mFrame % 10 < 5) canvas.drawRect(0, 0, 3, 3, with(null, 0xff00ff00));
            }
        });
        // A view with an outline, in which the bitmap from above is drawn.
        final View outlined = add(root, 530, 120, canvas -> canvas.drawBitmap(mPicture, null, new RectF(0, 0, 120, 100), null));
        outlined.setOutlineProvider(new ViewOutlineProvider() {
            @Override
            public void getOutline(View v, Outline outline) {
                outline.setRoundRect(0, 0, v.getWidth(), v.getHeight(), 25);
            }
        });
        outlined.setClipToOutline(true);
        // The second half of the time: a layer whose paint changes, and one of its own with a hole.
        mLayered = add(root, 10, 200, canvas -> {
            canvas.drawColor(0xffc0c0c0);
            canvas.drawCircle(60, 50, 30, with(PorterDuff.Mode.CLEAR, 0));
        });
        mLayered.setVisibility(View.GONE);
        mWindow = view(canvas -> {
            canvas.drawColor(0xffff0000);
            canvas.drawCircle(20 + mFrame / 3, 40, 15, with(PorterDuff.Mode.CLEAR, 0));
        });
        setContentView(root);
        Choreographer.getInstance().postFrameCallback(this);
    }

    @Override
    public void doFrame(long time) {
        mFrame++;
        if (mFrame % 3 == 0) new Canvas(mPicture).drawLine(0, mFrame % 64, 64, mFrame % 64, with(null, 0xff000000 | mFrame * 0x20503));
        if (mFrame % 7 == 0) mPicture.setPixels(new int[] {-1, 0, -1, 0}, 0, 2, mFrame % 60, 5, 2, 2);
        if (mFrame % 11 == 0) new Canvas(mPicture).drawCircle(mFrame % 64, 32, 6, with(PorterDuff.Mode.CLEAR, 0));
        if (mFrame % 13 == 0) mTile.eraseColor(0xff000000 | mFrame * 0x102030);
        if (mFrame == 60) {
            mLayered.setVisibility(View.VISIBLE);
            final WindowManager.LayoutParams p = new WindowManager.LayoutParams(100, 80, WindowManager.LayoutParams.TYPE_APPLICATION,
                    WindowManager.LayoutParams.FLAG_NOT_FOCUSABLE | WindowManager.LayoutParams.FLAG_NOT_TOUCHABLE, PixelFormat.TRANSLUCENT);
            p.gravity = Gravity.TOP | Gravity.LEFT;
            p.x = 250;
            p.y = 40;
            getWindowManager().addView(mWindow, p);
        }
        if (mFrame >= 60 && mFrame < 100) {
            mLayerPaint.setAlpha(255 - mFrame);
            if (mFrame % 10 == 0) mLayerPaint.setColorFilter(new LightingColorFilter(0xff000000 | mFrame * 0x20202, 0x000010));
            mLayered.setLayerType(View.LAYER_TYPE_HARDWARE, mLayerPaint);
            mWindow.invalidate();
        }
        if (mFrame == 100) {
            mLayered.setVisibility(View.GONE);
            getWindowManager().removeView(mWindow);
        }
        getWindow().getDecorView().invalidate();
        if (mFrame < FRAMES) Choreographer.getInstance().postFrameCallback(this);
        else Report.result("redrawn", mFrame);
    }
}
