package android.graphics;

import android.util.DisplayMetrics;
import java.util.ArrayList;
import java.util.Arrays;
import java.util.function.Consumer;

/**
 * Draws into a host pixel buffer: a window surface or a Bitmap. The matrix is
 * a full affine transform; clipping is to device-space rectangles and to paths, of
 * which a clipRect() in a rotated space is one. A Canvas without a target
 * discards what is drawn, as a Canvas without a Bitmap does on Android.
 * A layer is a Bitmap of its own, which restore() draws.
 */
public class Canvas {
    public static final int ALL_SAVE_FLAG = 0x1F;
    public static final int MATRIX_SAVE_FLAG = 0x01;
    public static final int CLIP_SAVE_FLAG = 0x02;

    public enum EdgeType {
        BW, AA
    }

    public enum VertexMode {
        TRIANGLES, TRIANGLE_STRIP, TRIANGLE_FAN
    }

    private static final int SRC_OVER = PorterDuff.Mode.SRC_OVER.ordinal();

    /** Whether there are transfer modes and layers. Read at the first use, when the natives are there. */
    private static final class Blends {
        private static final int WAY = nativeBlends();
        static final boolean ON = WAY != 0;
        /** Whether a picture can stand for a shader that the renderer does not know: it has to paint a BitmapShader. */
        static final boolean PICTURES = WAY == 2;
    }

    /** Whether paths clip as they are, and not to their bounds. */
    private static final class ClipPaths {
        private static final int WAY = nativeClipsPaths();  // ClipPaths in src/hle/graphics_natives.cpp
        static final boolean ON = WAY != 0;
        static final boolean GROUPS = WAY == 2;
        static final int EVEN_ODD = 1, OUT = 2, HARD = 4, GROUP = 8;  // render.h: kClip...
    }

    private long mTarget;
    private Bitmap mBitmap;
    private int mWidth;
    private int mHeight;
    private int mDensity = Bitmap.DENSITY_NONE;

    private final Matrix mMatrix = new Matrix();
    private float mClipL, mClipT, mClipR, mClipB;
    private float mAlpha = 1f;
    private final ArrayList<float[]> mSaves = new ArrayList<float[]>();
    private static final int STATE = 14;
    /** What state() fills, and then the paths of the clip, which no one changes: a further one makes a new array. */
    private float[] mState = new float[STATE];
    private final ArrayList<float[]> mStates = new ArrayList<float[]>();  // of mSaves
    /** The last path of mState, if that is a clipRect() in a rotated space. */
    private Turned mTurned;
    private final ArrayList<Turned> mTurns = new ArrayList<Turned>();  // of mSaves

    /** Kept for what lies within it, which needs no such path: leaveOut(). */
    private static final class Turned {
        final float[] before;  // mState without it
        final Turned outer;    // the last one there
        final float left, top, right, bottom;
        final Matrix inverse = new Matrix();
        final boolean flat;

        Turned(float[] before, Turned outer, Matrix matrix, float left, float top, float right, float bottom) {
            this.before = before;
            this.outer = outer;
            this.left = left;
            this.top = top;
            this.right = right;
            this.bottom = bottom;
            flat = !matrix.invert(inverse);
        }

        /** Whether these bounds in a space of this matrix lie within it, for what can be seen. */
        boolean holds(Matrix matrix, float l, float t, float r, float b) {
            if (flat) return false;
            final Matrix here = new Matrix(matrix);
            here.postConcat(inverse);
            final RectF bounds = new RectF(l, t, r, b);
            here.mapRect(bounds);
            final float near = 0.02f;
            return bounds.left >= left - near && bounds.top >= top - near && bounds.right <= right + near && bounds.bottom <= bottom + near;
        }
    }

    /** Where saveLayer() draws to, and what the canvas had before. */
    private static final class Layer {
        Bitmap bitmap;
        Paint paint;
        int saves;
        long target;
        int left, top, blends;
        float[] state;
    }

    private final ArrayList<Layer> mLayers = new ArrayList<Layer>();
    private int mLeft, mTop;  // of the target, the layer or 0
    private int mBlends;
    private int mGroups;

    public Canvas() {
        this(0L, 0, 0);
    }

    public Canvas(Bitmap bitmap) {
        if (!bitmap.isMutable()) throw new IllegalStateException("Immutable bitmap passed to Canvas constructor");
        mBitmap = bitmap;
        mTarget = bitmap.mNativePtr;
        mWidth = bitmap.getWidth();
        mHeight = bitmap.getHeight();
        mDensity = bitmap.getDensity();
        resetClip();
    }

    /** Runtime-internal: a canvas over host surface `target` (see ViewRootImpl). */
    public Canvas(long target, int width, int height) {
        mTarget = target;
        mWidth = width;
        mHeight = height;
        mDensity = DisplayMetrics.DENSITY_DEVICE_STABLE;
        resetClip();
    }

    private void resetClip() {
        mClipL = 0;
        mClipT = 0;
        mClipR = mWidth;
        mClipB = mHeight;
    }

    public void setBitmap(Bitmap bitmap) {
        if (bitmap != null && !bitmap.isMutable()) throw new IllegalStateException();
        mBitmap = bitmap;
        mTarget = bitmap != null ? bitmap.mNativePtr : 0;
        mWidth = bitmap != null ? bitmap.getWidth() : 0;
        mHeight = bitmap != null ? bitmap.getHeight() : 0;
        mDensity = bitmap != null ? bitmap.getDensity() : Bitmap.DENSITY_NONE;
        mMatrix.reset();
        mSaves.clear();
        mStates.clear();
        mState = new float[STATE];
        mTurns.clear();
        mTurned = null;
        for (Layer l : mLayers) l.bitmap.recycle();
        mLayers.clear();
        mLeft = mTop = mBlends = 0;
        mAlpha = 1f;
        resetClip();
    }

    public int getWidth() {
        return mWidth;
    }

    public int getHeight() {
        return mHeight;
    }

    public int getDensity() {
        return mDensity;
    }

    public void setDensity(int density) {
        mDensity = density;
    }

    public boolean isHardwareAccelerated() {
        return false;
    }

    public boolean isOpaque() {
        return mBitmap == null;
    }

    public int getMaximumBitmapWidth() {
        return 16384;
    }

    public int getMaximumBitmapHeight() {
        return 16384;
    }

    // --- save / restore ---------------------------------------------------------

    public int save() {
        float[] s = new float[14];
        mMatrix.getValues(s);
        s[9] = mClipL;
        s[10] = mClipT;
        s[11] = mClipR;
        s[12] = mClipB;
        s[13] = mAlpha;
        mSaves.add(s);
        mStates.add(mState);
        mTurns.add(mTurned);
        return mSaves.size();
    }

    public int save(int saveFlags) {
        return save();
    }

    public int saveLayer(RectF bounds, Paint paint) {
        if (!Blends.ON) return saveFaded(paint != null ? paint.getAlpha() : 255);
        if (bounds != null) return saveLayer(bounds.left, bounds.top, bounds.right, bounds.bottom, paint);
        final int count = save();
        startLayer(paint);
        return count;
    }

    public int saveLayer(RectF bounds, Paint paint, int saveFlags) {
        return saveLayer(bounds, paint);
    }

    public int saveLayer(float left, float top, float right, float bottom, Paint paint) {
        if (!Blends.ON) return saveLayer(null, paint);
        final int count = save();
        // Skia lets a paint that changes empty pixels fill the clip: SkCanvas::internalSaveLayer.
        if (paint == null || !paint.changesEmpty()) clipBounds(left, top, right, bottom);
        startLayer(paint);
        return count;
    }

    private void startLayer(Paint paint) {
        if (skip()) return;
        final Layer l = new Layer();
        l.bitmap = Bitmap.createBitmap((int) (mClipR - mClipL), (int) (mClipB - mClipT), Bitmap.Config.ARGB_8888);
        l.paint = paint != null ? new Paint(paint) : new Paint();
        l.saves = mSaves.size();
        l.target = mTarget;
        l.left = mLeft;
        l.top = mTop;
        l.blends = mBlends;
        l.state = mState;
        mLayers.add(l);
        mTarget = l.bitmap.mNativePtr;
        mLeft = (int) mClipL;
        mTop = (int) mClipT;
        mBlends = 0;
        mAlpha = 1f;
        mState = new float[STATE];  // the paths clip the layer
        mTurned = null;
    }

    /** With the matrix, clip and alpha from before the layer. */
    private void drawLayer(Layer l) {
        final int left = mLeft, top = mTop, width = l.bitmap.getWidth(), height = l.bitmap.getHeight();
        mTarget = l.target;
        mLeft = l.left;
        mTop = l.top;
        mBlends = l.blends;
        final Matrix matrix = new Matrix(mMatrix);
        mMatrix.reset();
        bitmap(l.bitmap, 0, 0, width, height, left, top, left + width, top + height, l.paint);
        mMatrix.set(matrix);
        l.bitmap.recycle();
    }

    public int saveLayer(float left, float top, float right, float bottom, Paint paint, int saveFlags) {
        return saveLayer(left, top, right, bottom, paint);
    }

    public int saveLayerAlpha(RectF bounds, int alpha) {
        final Paint paint = new Paint();
        paint.setAlpha(Math.max(0, Math.min(255, alpha)));
        return saveLayer(bounds, paint);
    }

    /** Runtime-internal: a cheap saveLayerAlpha(), with the alpha in everything that is drawn and not in all of it at once. */
    public int saveFaded(int alpha) {
        final int count = save();
        mAlpha *= alpha / 255f;
        return count;
    }

    /**
     * Runtime-internal: saveLayerAlpha() for what only draws over: a transfer mode sees what is below the layer, and not what is in it.
     * On Windows the canvas mixes it itself, without a bitmap.
     */
    public int saveGroup(float left, float top, float right, float bottom, int alpha) {
        if (!Blends.ON || alpha <= 0) return saveFaded(alpha);
        if (!ClipPaths.GROUPS) return saveLayerAlpha(left, top, right, bottom, alpha);
        final int count = save();
        if (!clipBounds(left, top, right, bottom)) return count;
        addClip(ClipPaths.GROUP, new float[] {alpha / 255f * mAlpha, ++mGroups}, 2);
        mAlpha = 1f;
        return count;
    }

    public int saveLayerAlpha(RectF bounds, int alpha, int saveFlags) {
        return saveLayerAlpha(bounds, alpha);
    }

    public int saveLayerAlpha(float left, float top, float right, float bottom, int alpha) {
        return saveLayerAlpha(new RectF(left, top, right, bottom), alpha);
    }

    public int saveLayerAlpha(float left, float top, float right, float bottom, int alpha, int saveFlags) {
        return saveLayerAlpha(left, top, right, bottom, alpha);
    }

    public int getSaveCount() {
        return mSaves.size() + 1;
    }

    public void restore() {
        if (mSaves.isEmpty()) throw new IllegalStateException("Underflow in restore - more restores than saves");
        final int saves = mSaves.size(), layers = mLayers.size();
        float[] s = mSaves.remove(saves - 1);
        float[] m = new float[9];
        System.arraycopy(s, 0, m, 0, 9);
        mMatrix.setValues(m);
        mClipL = s[9];
        mClipT = s[10];
        mClipR = s[11];
        mClipB = s[12];
        mAlpha = s[13];
        mState = mStates.remove(saves - 1);
        mTurned = mTurns.remove(saves - 1);
        if (layers > 0 && mLayers.get(layers - 1).saves == saves) drawLayer(mLayers.remove(layers - 1));
    }

    public void restoreToCount(int saveCount) {
        if (saveCount < 1) throw new IllegalArgumentException("Underflow in restoreToCount - more restores than saves");
        while (getSaveCount() > saveCount) restore();
    }

    // --- matrix -------------------------------------------------------------------

    public void translate(float dx, float dy) {
        if (dx != 0 || dy != 0) mMatrix.preTranslate(dx, dy);
    }

    public void scale(float sx, float sy) {
        if (sx != 1 || sy != 1) mMatrix.preScale(sx, sy);
    }

    public final void scale(float sx, float sy, float px, float py) {
        if (sx == 1 && sy == 1) return;
        translate(px, py);
        scale(sx, sy);
        translate(-px, -py);
    }

    public void rotate(float degrees) {
        if (degrees != 0) mMatrix.preRotate(degrees);
    }

    public final void rotate(float degrees, float px, float py) {
        if (degrees == 0) return;
        translate(px, py);
        rotate(degrees);
        translate(-px, -py);
    }

    public void skew(float sx, float sy) {
        if (sx != 0 || sy != 0) mMatrix.preSkew(sx, sy);
    }

    public void concat(Matrix matrix) {
        if (matrix != null) mMatrix.preConcat(matrix);
    }

    public void setMatrix(Matrix matrix) {
        if (matrix == null) mMatrix.reset(); else mMatrix.set(matrix);
    }

    @Deprecated
    public void getMatrix(Matrix ctm) {
        ctm.set(mMatrix);
    }

    public final Matrix getMatrix() {
        return new Matrix(mMatrix);
    }

    // --- clip -----------------------------------------------------------------------

    /** Without smooth edges (SkiaCanvas::clipRect). */
    public boolean clipRect(float left, float top, float right, float bottom) {
        if (!clipBounds(left, top, right, bottom)) return false;
        return keepsRects() || !ClipPaths.ON || clipTurned(left, top, right, bottom);
    }

    private boolean clipTurned(float left, float top, float right, float bottom) {
        leaveOut(left, top, right, bottom);
        final Turned turned = new Turned(mState, mTurned, mMatrix, left, top, right, bottom);
        final Path path = new Path();
        path.addRect(left, top, right, bottom, Path.Direction.CW);
        addPath(path, mMatrix, ClipPaths.HARD);
        mTurned = turned;
        return true;
    }

    /**
     * Leaves out the turned rectangles at the end of the clip that something with these bounds lies within: each would be a layer
     * that at most cuts its smooth edges.
     */
    private void leaveOut(float left, float top, float right, float bottom) {
        for (; mTurned != null && mTurned.holds(mMatrix, left, top, right, bottom); mTurned = mTurned.outer) mState = mTurned.before;
    }

    /** To the pixels around a rectangle. */
    private boolean clipBounds(float left, float top, float right, float bottom) {
        RectF r = new RectF(left, top, right, bottom);
        mMatrix.mapRect(r);
        mClipL = Math.max(mClipL, (float) Math.floor(r.left + 0.001f));
        mClipT = Math.max(mClipT, (float) Math.floor(r.top + 0.001f));
        mClipR = Math.min(mClipR, (float) Math.ceil(r.right - 0.001f));
        mClipB = Math.min(mClipB, (float) Math.ceil(r.bottom - 0.001f));
        return mClipL < mClipR && mClipT < mClipB;
    }

    public boolean clipRect(int left, int top, int right, int bottom) {
        return clipRect((float) left, (float) top, (float) right, (float) bottom);
    }

    public boolean clipRect(Rect rect) {
        return clipRect(rect.left, rect.top, rect.right, rect.bottom);
    }

    public boolean clipRect(RectF rect) {
        return clipRect(rect.left, rect.top, rect.right, rect.bottom);
    }

    public boolean clipRect(RectF rect, Region.Op op) {
        return clipRect(rect.left, rect.top, rect.right, rect.bottom, op);
    }

    public boolean clipRect(Rect rect, Region.Op op) {
        return clipRect(rect.left, rect.top, rect.right, rect.bottom, op);
    }

    /** Only INTERSECT and DIFFERENCE clip: Android has thrown for the others since API 28. */
    public boolean clipRect(float left, float top, float right, float bottom, Region.Op op) {
        if (op == Region.Op.INTERSECT) return clipRect(left, top, right, bottom);
        if (op == Region.Op.DIFFERENCE) return clipOutRect(left, top, right, bottom);
        return !isClipEmpty();
    }

    /** To all but the rectangle, without smooth edges (SkiaCanvas::clipRect). */
    public boolean clipOutRect(float left, float top, float right, float bottom) {
        if (!ClipPaths.ON || isClipEmpty()) return !isClipEmpty();
        final RectF r = new RectF(left, top, right, bottom);
        if (keepsRects()) {
            mMatrix.mapRect(r);
            return clipOutPixels(r);
        }
        final Path path = new Path();
        path.addRect(r, Path.Direction.CW);
        return addPath(path, mMatrix, ClipPaths.OUT | ClipPaths.HARD);
    }

    public boolean clipOutRect(int left, int top, int right, int bottom) {
        return clipOutRect((float) left, (float) top, (float) right, (float) bottom);
    }

    public boolean clipOutRect(RectF rect) {
        return clipOutRect(rect.left, rect.top, rect.right, rect.bottom);
    }

    public boolean clipOutRect(Rect rect) {
        return clipOutRect(rect.left, rect.top, rect.right, rect.bottom);
    }

    public boolean clipPath(Path path) {
        return clipPath(path, false);
    }

    public boolean clipPath(Path path, Region.Op op) {
        if (op == Region.Op.INTERSECT) return clipPath(path);
        if (op == Region.Op.DIFFERENCE) return clipOutPath(path);
        return !isClipEmpty();
    }

    public boolean clipOutPath(Path path) {
        return clipPath(path, true);
    }

    /** Runtime-internal: whether paths clip as they are (AXRB_DIRECT_CLIP_PATHS). */
    public static boolean clipsPaths() {
        return ClipPaths.ON;
    }

    /**
     * Runtime-internal: to the outline of a view, if that is a rectangle, with or without round corners. Android ignores others:
     * clipOutline() in RenderNodeDrawable.cpp.
     */
    public void clipOutline(Outline outline) {
        final Rect r = outline.mRect;
        if (r == null) return;
        if (!(outline.mRadius > 0)) {
            clipRect(r);
            return;
        }
        final Path path = new Path();
        path.addRoundRect(new RectF(r), outline.mRadius, outline.mRadius, Path.Direction.CW);
        clipPath(path);
    }

    /** With smooth edges (SkiaCanvas::clipPath), and with `out` to all but the path. */
    private boolean clipPath(Path path, boolean out) {
        final RectF b = new RectF();
        path.computeBounds(b, true);
        if (!ClipPaths.ON) return out ? !isClipEmpty() : clipBounds(b.left, b.top, b.right, b.bottom);
        if (isClipEmpty()) return false;
        if (path.isInverseFillType()) {
            out = !out;
        } else if (keepsRects() && path.isRect(b)) {
            // SkRasterClip::op: near enough to whole pixels a rectangle has no smooth edges.
            final RectF r = new RectF(b);
            mMatrix.mapRect(r);
            if (nearlyWhole(r.left) && nearlyWhole(r.top) && nearlyWhole(r.right) && nearlyWhole(r.bottom)) {
                if (out) return clipOutPixels(r);
                mClipL = Math.max(mClipL, Math.round(r.left));
                mClipT = Math.max(mClipT, Math.round(r.top));
                mClipR = Math.min(mClipR, Math.round(r.right));
                mClipB = Math.min(mClipB, Math.round(r.bottom));
                return !isClipEmpty();
            }
        }
        if (out) {
            final RectF r = new RectF(b);
            mMatrix.mapRect(r);
            if (r.right <= mClipL || r.left >= mClipR || r.bottom <= mClipT || r.top >= mClipB) return true;
        } else {
            if (!clipBounds(b.left, b.top, b.right, b.bottom)) return false;
            leaveOut(b.left, b.top, b.right, b.bottom);
        }
        final Path.FillType type = path.getFillType();
        final boolean evenOdd = type == Path.FillType.EVEN_ODD || type == Path.FillType.INVERSE_EVEN_ODD;
        return addPath(path, mMatrix, (evenOdd ? ClipPaths.EVEN_ODD : 0) | (out ? ClipPaths.OUT : 0));
    }

    private static boolean nearlyWhole(float x) {
        return Math.abs(x - Math.round(x)) < 0.125f;
    }

    /** Whether a rectangle is still one with this matrix: scaled, moved, turned by 90 degrees. */
    private boolean keepsRects() {
        final float[] m = mMatrix.m;
        return (m[Matrix.MSKEW_X] == 0 && m[Matrix.MSKEW_Y] == 0) || (m[Matrix.MSCALE_X] == 0 && m[Matrix.MSCALE_Y] == 0);
    }

    /** To all but a rectangle of the target. If that leaves a rectangle, it is one like any other. */
    private boolean clipOutPixels(RectF rect) {
        final float l = Math.round(rect.left), t = Math.round(rect.top), r = Math.round(rect.right), b = Math.round(rect.bottom);
        if (Math.max(l, mClipL) >= Math.min(r, mClipR) || Math.max(t, mClipT) >= Math.min(b, mClipB)) return true;
        final boolean wide = l <= mClipL && r >= mClipR, high = t <= mClipT && b >= mClipB;
        if (wide && t <= mClipT) {
            mClipT = b;
        } else if (wide && b >= mClipB) {
            mClipB = t;
        } else if (high && l <= mClipL) {
            mClipL = r;
        } else if (high && r >= mClipR) {
            mClipR = l;
        } else {
            final Path path = new Path();
            path.addRect(l, t, r, b, Path.Direction.CW);
            return addPath(path, null, ClipPaths.OUT | ClipPaths.HARD);
        }
        return !isClipEmpty();
    }

    private boolean addPath(Path path, Matrix matrix, int flags) {
        final Path p = new Path();
        p.addPath(path, matrix);
        addClip(flags, p.mOps, p.mCount);
        return true;
    }

    private void addClip(int flags, float[] numbers, int count) {
        final float[] state = Arrays.copyOf(mState, mState.length + 6 + count);
        int at = mState.length;
        state[at++] = flags;
        state[at++] = mClipL;
        state[at++] = mClipT;
        state[at++] = mClipR;
        state[at++] = mClipB;
        state[at++] = count;
        System.arraycopy(numbers, 0, state, at, count);
        mState = state;
        mTurned = null;
    }

    public boolean isClipEmpty() {
        return mClipL >= mClipR || mClipT >= mClipB;
    }

    public boolean getClipBounds(Rect bounds) {
        Matrix inverse = new Matrix();
        RectF r = new RectF(mClipL, mClipT, mClipR, mClipB);
        if (mMatrix.invert(inverse)) inverse.mapRect(r);
        bounds.set((int) Math.floor(r.left), (int) Math.floor(r.top), (int) Math.ceil(r.right),
                (int) Math.ceil(r.bottom));
        return !isClipEmpty();
    }

    public final Rect getClipBounds() {
        Rect r = new Rect();
        getClipBounds(r);
        return r;
    }

    public boolean quickReject(float left, float top, float right, float bottom, EdgeType type) {
        if (isClipEmpty()) return true;
        RectF r = new RectF(left, top, right, bottom);
        mMatrix.mapRect(r);
        return r.right <= mClipL || r.left >= mClipR || r.bottom <= mClipT || r.top >= mClipB;
    }

    public boolean quickReject(float left, float top, float right, float bottom) {
        return quickReject(left, top, right, bottom, EdgeType.AA);
    }

    public boolean quickReject(RectF rect, EdgeType type) {
        return quickReject(rect.left, rect.top, rect.right, rect.bottom, type);
    }

    public boolean quickReject(Path path, EdgeType type) {
        RectF b = new RectF();
        path.computeBounds(b, false);
        return quickReject(b, type);
    }

    // --- state to host ----------------------------------------------------------------

    private boolean skip() {
        return mTarget == 0 || isClipEmpty() || mAlpha <= 0;
    }

    private float[] state(int mode) {
        float[] m = mMatrix.m;
        mState[0] = m[Matrix.MSCALE_X];
        mState[1] = m[Matrix.MSKEW_Y];
        mState[2] = m[Matrix.MSKEW_X];
        mState[3] = m[Matrix.MSCALE_Y];
        mState[4] = m[Matrix.MTRANS_X] - mLeft;
        mState[5] = m[Matrix.MTRANS_Y] - mTop;
        mState[6] = mClipL - mLeft;
        mState[7] = mClipT - mTop;
        mState[8] = mClipR - mLeft;
        mState[9] = mClipB - mTop;
        mState[10] = mAlpha;
        mState[11] = mode;
        mState[12] = -mLeft;
        mState[13] = -mTop;
        if (mode != SRC_OVER && Blends.ON) mBlends++;
        return mState;
    }

    private float[] state(Paint paint) {
        return state(paint != null && Blends.ON ? paint.hostMode() : SRC_OVER);
    }

    /** For a shape with these bounds, beyond which its stroke reaches as far as `around`. */
    private float[] state(Paint paint, float around, float left, float top, float right, float bottom) {
        if (mTurned == null) return state(paint);
        final float[] all = mState;
        final Turned turned = mTurned;
        leaveOut(left - around, top - around, right + around, bottom + around);
        final float[] state = state(paint);
        mState = all;
        mTurned = turned;
        return state;
    }

    /** How far the stroke of a shape without corners reaches, or 0 if there is none. */
    private static float around(Paint paint) {
        return paint.getStyle() == Paint.Style.FILL ? 0 : Math.max(paint.getStrokeWidth(), 1) / 2;
    }

    private static boolean composes(Paint paint) {
        return paint.getShader() != null && paint.getShader().needsPicture() && Blends.PICTURES;
    }

    /**
     * Calls `draw` with a picture of what the paint's shader paints in its place (Shader.needsPicture()). The picture lies on the
     * pixels of the canvas, and has room for a shape with these bounds and its stroke.
     */
    private void composed(Paint paint, float left, float top, float right, float bottom, Consumer<Paint> draw) {
        final Matrix matrix = new Matrix();
        if (!mMatrix.invert(matrix)) return;
        final float around = Math.max(paint.getStrokeWidth(), 1) / 2 * Math.max(paint.getStrokeMiter(), 1.5f);
        final RectF r = new RectF(left - around, top - around, right + around, bottom + around);
        mMatrix.mapRect(r);
        final int l = (int) Math.max(mClipL, Math.floor(r.left) - 1), t = (int) Math.max(mClipT, Math.floor(r.top) - 1);
        final int width = (int) Math.min(mClipR, Math.ceil(r.right) + 1) - l, height = (int) Math.min(mClipB, Math.ceil(r.bottom) + 1) - t;
        if (width <= 0 || height <= 0) return;
        matrix.preTranslate(l, t);
        final Shader shader = paint.getShader();
        synchronized (shader) {  // which may use its picture again
            final Bitmap picture = shader.picture(mMatrix, l, t, width, height);
            if (picture == null) return;
            final BitmapShader pixels = new BitmapShader(picture, Shader.TileMode.CLAMP, Shader.TileMode.CLAMP);
            pixels.setLocalMatrix(matrix);
            pixels.setFilterMode(BitmapShader.FILTER_MODE_NEAREST);
            final Paint with = new Paint(paint);
            with.setShader(pixels);
            draw.accept(with);
            shader.drawn(picture);
        }
    }

    /** Runtime-internal: AXRB_DIRECT_BLEND. */
    public static boolean canBlend() {
        return Blends.ON;
    }

    /** Runtime-internal: whether a SweepGradient is painted as one. */
    public static boolean canSweep() {
        return Blends.PICTURES;
    }

    /** Runtime-internal: how often what was there in this layer has been more than drawn over. */
    public int blends() {
        return mBlends;
    }

    // --- drawing --------------------------------------------------------------------------

    public void drawColor(int color) {
        drawColor(color, PorterDuff.Mode.SRC_OVER);
    }

    public void drawColor(int color, PorterDuff.Mode mode) {
        if (skip()) return;
        if (!Blends.ON && mode != PorterDuff.Mode.CLEAR && mode != PorterDuff.Mode.SRC) mode = PorterDuff.Mode.SRC_OVER;
        nativeClear(mTarget, state(mode.ordinal()), color);
    }

    /** Runtime-internal: clears the clip in all layers, for what is behind the window. */
    public void punchHole() {
        if (skip()) return;
        final int blends = mBlends, left = mLeft, top = mTop;
        final float[] state = mState;
        long target = mTarget;
        for (int i = mLayers.size() - 1; ; i--) {
            nativeClear(target, state(PorterDuff.Mode.CLEAR.ordinal()), 0);
            if (i < 0) break;
            target = mLayers.get(i).target;
            mLeft = mLayers.get(i).left;
            mTop = mLayers.get(i).top;
            // The paths from before the layer, and those in it.
            final float[] outer = mLayers.get(i).state, inner = mState;
            mState = Arrays.copyOf(outer, outer.length + inner.length - STATE);
            System.arraycopy(inner, STATE, mState, outer.length, inner.length - STATE);
        }
        mLeft = left;
        mTop = top;
        mState = state;
        mBlends = blends;
    }

    public void drawRGB(int r, int g, int b) {
        drawColor(Color.rgb(r, g, b));
    }

    public void drawARGB(int a, int r, int g, int b) {
        drawColor(Color.argb(a, r, g, b));
    }

    public void drawPaint(Paint paint) {
        if (skip()) return;
        if (paint.getShader() == null) {
            nativeClear(mTarget, state(paint), paint.hostColor());
            return;
        }
        Rect b = getClipBounds();
        drawRect(b.left, b.top, b.right, b.bottom, paint);
    }

    public void drawRect(float left, float top, float right, float bottom, Paint paint) {
        drawRoundRect(left, top, right, bottom, 0, 0, paint);
    }

    public void drawRect(Rect r, Paint paint) {
        drawRect(r.left, r.top, r.right, r.bottom, paint);
    }

    public void drawRect(RectF r, Paint paint) {
        drawRect(r.left, r.top, r.right, r.bottom, paint);
    }

    public void drawRoundRect(RectF rect, float rx, float ry, Paint paint) {
        drawRoundRect(rect.left, rect.top, rect.right, rect.bottom, rx, ry, paint);
    }

    public void drawRoundRect(float left, float top, float right, float bottom, float rx, float ry, Paint paint) {
        if (skip() || !(left < right) || !(top < bottom)) return;
        if (composes(paint)) {
            composed(paint, left, top, right, bottom, p -> drawRoundRect(left, top, right, bottom, rx, ry, p));
            return;
        }
        nativeDrawRect(mTarget, state(paint, around(paint), left, top, right, bottom), left, top, right, bottom,
                Math.max(0, rx), Math.max(0, ry), paint.hostColor(), paint.hostFlags(), paint.getStrokeWidth(), paint.getStrokeMiter(),
                paint.hostShader());
    }

    public void drawOval(RectF oval, Paint paint) {
        drawOval(oval.left, oval.top, oval.right, oval.bottom, paint);
    }

    public void drawOval(float left, float top, float right, float bottom, Paint paint) {
        if (skip() || !(left < right) || !(top < bottom)) return;
        if (composes(paint)) {
            composed(paint, left, top, right, bottom, p -> drawOval(left, top, right, bottom, p));
            return;
        }
        nativeDrawOval(mTarget, state(paint, around(paint), left, top, right, bottom), left, top, right, bottom,
                paint.hostColor(), paint.hostFlags(), paint.getStrokeWidth(), paint.getStrokeMiter(), paint.hostShader());
    }

    public void drawCircle(float cx, float cy, float radius, Paint paint) {
        if (radius <= 0) return;
        drawOval(cx - radius, cy - radius, cx + radius, cy + radius, paint);
    }

    public void drawArc(RectF oval, float startAngle, float sweepAngle, boolean useCenter, Paint paint) {
        drawArc(oval.left, oval.top, oval.right, oval.bottom, startAngle, sweepAngle, useCenter, paint);
    }

    public void drawArc(float left, float top, float right, float bottom, float startAngle, float sweepAngle,
            boolean useCenter, Paint paint) {
        if (skip() || !(left < right) || !(top < bottom) || sweepAngle == 0) return;
        if (composes(paint)) {
            composed(paint, left, top, right, bottom, p -> drawArc(left, top, right, bottom, startAngle, sweepAngle, useCenter, p));
            return;
        }
        nativeDrawArc(mTarget, state(paint, 1.5f * around(paint), left, top, right, bottom), left, top, right, bottom,
                startAngle, sweepAngle, useCenter, paint.hostColor(), paint.hostFlags(), paint.getStrokeWidth(), paint.getStrokeMiter(),
                paint.hostShader());
    }

    public void drawLine(float startX, float startY, float stopX, float stopY, Paint paint) {
        if (skip()) return;
        if (composes(paint)) {
            composed(paint, Math.min(startX, stopX), Math.min(startY, stopY), Math.max(startX, stopX), Math.max(startY, stopY),
                    p -> drawLine(startX, startY, stopX, stopY, p));
            return;
        }
        // Lines are always stroked, whatever the paint style.
        int flags = (paint.hostFlags() & ~(3 << 8)) | (1 << 8);
        // The corners of square ends reach further than half of the width if the line is slanted.
        final float[] state = state(paint, 1.5f * Math.max(paint.getStrokeWidth(), 1) / 2, Math.min(startX, stopX), Math.min(startY, stopY),
                Math.max(startX, stopX), Math.max(startY, stopY));
        nativeDrawLine(mTarget, state, startX, startY, stopX, stopY, paint.hostColor(), flags,
                paint.getStrokeWidth(), paint.getStrokeMiter(), paint.hostShader());
    }

    public void drawLines(float[] pts, int offset, int count, Paint paint) {
        for (int i = offset; i + 3 < offset + count; i += 4) drawLine(pts[i], pts[i + 1], pts[i + 2], pts[i + 3], paint);
    }

    public void drawLines(float[] pts, Paint paint) {
        drawLines(pts, 0, pts.length, paint);
    }

    public void drawPoint(float x, float y, Paint paint) {
        float r = Math.max(1f, paint.getStrokeWidth()) / 2;
        if (paint.getStrokeCap() == Paint.Cap.ROUND) {
            Paint p = new Paint(paint);
            p.setStyle(Paint.Style.FILL);
            drawCircle(x, y, r, p);
        } else {
            Paint p = new Paint(paint);
            p.setStyle(Paint.Style.FILL);
            drawRect(x - r, y - r, x + r, y + r, p);
        }
    }

    public void drawPoints(float[] pts, int offset, int count, Paint paint) {
        for (int i = offset; i + 1 < offset + count; i += 2) drawPoint(pts[i], pts[i + 1], paint);
    }

    public void drawPoints(float[] pts, Paint paint) {
        drawPoints(pts, 0, pts.length, paint);
    }

    public void drawPath(Path path, Paint paint) {
        if (skip()) return;
        if (composes(paint)) {
            final Path shape = path;
            final RectF b = new RectF(getClipBounds());
            if (!path.isInverseFillType()) path.computeBounds(b, false);
            composed(paint, b.left, b.top, b.right, b.bottom, p -> drawPath(shape, p));
            return;
        }
        Path.FillType ft = path.getFillType();
        if (Blends.ON && path.isInverseFillType() && paint.getStyle() == Paint.Style.FILL) {
            // All but the path, as in libraries that clear the corners of a picture.
            path = new Path(path);
            final Rect b = getClipBounds();
            path.addRect(b.left - 1, b.top - 1, b.right + 1, b.bottom + 1, Path.Direction.CW);
            ft = Path.FillType.EVEN_ODD;
        }
        if (path.isEmpty()) return;
        boolean evenOdd = ft == Path.FillType.EVEN_ODD || ft == Path.FillType.INVERSE_EVEN_ODD;
        final RectF bounds = new RectF();
        if (mTurned != null) path.computeBounds(bounds, false);
        final float[] state = state(paint, around(paint) * Math.max(paint.getStrokeMiter(), 1.5f), bounds.left, bounds.top,
                bounds.right, bounds.bottom);
        nativeDrawPath(mTarget, state, path.mOps, path.mCount, evenOdd, paint.hostColor(), paint.hostFlags(),
                paint.getStrokeWidth(), paint.getStrokeMiter(), paint.hostShader());
    }

    // --- bitmaps ------------------------------------------------------------------------------

    public void drawBitmap(Bitmap bitmap, float left, float top, Paint paint) {
        if (skip()) return;
        int w = bitmap.getWidth(), h = bitmap.getHeight();
        float dw = w, dh = h;
        if (mDensity != Bitmap.DENSITY_NONE && bitmap.getDensity() != Bitmap.DENSITY_NONE
                && bitmap.getDensity() != mDensity) {
            dw = Bitmap.scaleFromDensity(w, bitmap.getDensity(), mDensity);
            dh = Bitmap.scaleFromDensity(h, bitmap.getDensity(), mDensity);
        }
        bitmap(bitmap, 0, 0, w, h, left, top, left + dw, top + dh, paint);
    }

    public void drawBitmap(Bitmap bitmap, Rect src, RectF dst, Paint paint) {
        if (skip()) return;
        if (src == null) {
            bitmap(bitmap, 0, 0, bitmap.getWidth(), bitmap.getHeight(), dst.left, dst.top, dst.right, dst.bottom, paint);
        } else {
            bitmap(bitmap, src.left, src.top, src.right, src.bottom, dst.left, dst.top, dst.right, dst.bottom, paint);
        }
    }

    public void drawBitmap(Bitmap bitmap, Rect src, Rect dst, Paint paint) {
        if (skip()) return;
        if (src == null) {
            bitmap(bitmap, 0, 0, bitmap.getWidth(), bitmap.getHeight(), dst.left, dst.top, dst.right, dst.bottom, paint);
        } else {
            bitmap(bitmap, src.left, src.top, src.right, src.bottom, dst.left, dst.top, dst.right, dst.bottom, paint);
        }
    }

    public void drawBitmap(Bitmap bitmap, Matrix matrix, Paint paint) {
        if (skip()) return;
        save();
        concat(matrix);
        bitmap(bitmap, 0, 0, bitmap.getWidth(), bitmap.getHeight(), 0, 0, bitmap.getWidth(), bitmap.getHeight(), paint);
        restore();
    }

    public void drawBitmap(int[] colors, int offset, int stride, float x, float y, int width, int height,
            boolean hasAlpha, Paint paint) {
        if (width <= 0 || height <= 0) return;
        Bitmap b = Bitmap.createBitmap(colors, offset, stride, width, height, Bitmap.Config.ARGB_8888);
        drawBitmap(b, x, y, paint);
    }

    private void bitmap(Bitmap bitmap, float sl, float st, float sr, float sb, float dl, float dt, float dr, float db,
            Paint paint) {
        if (bitmap.isRecycled()) throw new RuntimeException("Canvas: trying to use a recycled bitmap " + bitmap);
        if (!(dl < dr) || !(dt < db)) return;
        boolean filter = paint == null || paint.isFilterBitmap() || !mMatrix.isIdentity() || (sr - sl) != (dr - dl)
                || (sb - st) != (db - dt);
        int color = paint != null ? paint.getColor() : Color.BLACK;
        final ColorFilter colorFilter = paint != null ? paint.getColorFilter() : null;
        final int[] spec = colorFilter != null ? colorFilter.spec() : null;
        final boolean mask = bitmap.getConfig() == Bitmap.Config.ALPHA_8;
        if (mask || spec != null) {
            final int width = bitmap.getWidth(), height = bitmap.getHeight();
            final Rect part = new Rect((int) sl, (int) st, (int) sr, (int) sb);  // they are whole numbers
            if (!part.intersect(0, 0, width, height)) return;
            if (width * height <= 65536) part.set(0, 0, width, height);  // one copy for all nine parts of a button
            if (!mask) color |= 0xffffff;
            // Most filters may as well come before the paint's alpha: then it is the same copy while a mask or an icon fades.
            int alpha = 255;
            if (spec == null || colorFilter.scales()) {
                alpha = color >>> 24;
                color |= 0xff000000;
            }
            synchronized (bitmap) {
                final long filtered = bitmap.filtered(color, spec, part);
                nativeDrawBitmap(mTarget, state(paint, 0, dl, dt, dr, db), filtered, sl - part.left, st - part.top, sr - part.left, sb - part.top, dl, dt, dr, db,
                        alpha, filter);
            }
            return;
        }
        nativeDrawBitmap(mTarget, state(paint, 0, dl, dt, dr, db), bitmap.mNativePtr, sl, st, sr, sb, dl, dt, dr, db, color >>> 24, filter);
    }

    // --- text ------------------------------------------------------------------------------------

    public void drawText(String text, float x, float y, Paint paint) {
        drawTextRun(text, x, y, paint);
    }

    public void drawText(String text, int start, int end, float x, float y, Paint paint) {
        if ((start | end | (end - start) | (text.length() - end)) < 0) throw new IndexOutOfBoundsException();
        drawTextRun(text.substring(start, end), x, y, paint);
    }

    public void drawText(CharSequence text, int start, int end, float x, float y, Paint paint) {
        if ((start | end | (end - start) | (text.length() - end)) < 0) throw new IndexOutOfBoundsException();
        drawTextRun(text.subSequence(start, end).toString(), x, y, paint);
    }

    public void drawText(char[] text, int index, int count, float x, float y, Paint paint) {
        if ((index | count) < 0 || index + count > text.length) throw new IndexOutOfBoundsException();
        drawTextRun(new String(text, index, count), x, y, paint);
    }

    public void drawTextRun(CharSequence text, int start, int end, int contextStart, int contextEnd, float x, float y,
            boolean isRtl, Paint paint) {
        drawText(text, start, end, x, y, paint);
    }

    public void drawTextOnPath(String text, Path path, float hOffset, float vOffset, Paint paint) {
        RectF b = new RectF();
        path.computeBounds(b, false);
        drawText(text, b.left + hOffset, b.top + vOffset, paint);
    }

    private void drawTextRun(String s, float x, float y, Paint paint) {
        if (skip() || s.length() == 0) return;
        if (composes(paint)) {
            final float left = x;
            final Rect b = getClipBounds();
            composed(paint, b.left, b.top, b.right, b.bottom, p -> drawTextRun(s, left, y, p));
            return;
        }
        Paint.Align align = paint.getTextAlign();
        if (align != Paint.Align.LEFT) {
            float w = paint.measureText(s);
            x -= align == Paint.Align.CENTER ? w / 2 : w;
        }
        if (paint.getTextScaleX() != 1f) {
            save();
            scale(paint.getTextScaleX(), 1, x, y);
            nativeDrawText(mTarget, state(paint), s, x, y, paint.getTextSize(), paint.hostWeight(), paint.hostFamily(),
                    paint.hostItalic(), paint.hostColor(), paint.hostFlags(), paint.hostShader());
            restore();
            return;
        }
        float[] state;
        if (mTurned != null) {
            final Paint.FontMetrics line = paint.getFontMetrics();
            state = state(paint, 0, x, y + line.top, x + paint.measureText(s), y + line.bottom);
        } else {
            state = state(paint);
        }
        nativeDrawText(mTarget, state, s, x, y, paint.getTextSize(), paint.hostWeight(), paint.hostFamily(),
                paint.hostItalic(), paint.hostColor(), paint.hostFlags(), paint.hostShader());
    }

    // --- natives ---------------------------------------------------------------------------------
    // state = {m11 m12 m21 m22 dx dy, clipL clipT clipR clipB, alpha, mode, dx dy of the clip paths, those: addClip()}

    private static native int nativeBlends();

    private static native int nativeClipsPaths();

    private static native void nativeClear(long target, float[] state, int color);

    private static native void nativeDrawRect(long target, float[] state, float l, float t, float r, float b,
            float rx, float ry, int color, int flags, float strokeWidth, float miter, float[] shader);

    private static native void nativeDrawOval(long target, float[] state, float l, float t, float r, float b,
            int color, int flags, float strokeWidth, float miter, float[] shader);

    private static native void nativeDrawArc(long target, float[] state, float l, float t, float r, float b,
            float start, float sweep, boolean useCenter, int color, int flags, float strokeWidth, float miter,
            float[] shader);

    private static native void nativeDrawLine(long target, float[] state, float x0, float y0, float x1, float y1,
            int color, int flags, float strokeWidth, float miter, float[] shader);

    private static native void nativeDrawPath(long target, float[] state, float[] ops, int count, boolean evenOdd,
            int color, int flags, float strokeWidth, float miter, float[] shader);

    private static native void nativeDrawBitmap(long target, float[] state, long bitmap, float sl, float st, float sr,
            float sb, float dl, float dt, float dr, float db, int alpha, boolean filter);

    private static native void nativeDrawText(long target, float[] state, String text, float x, float y, float size,
            int weight, int family, boolean italic, int color, int flags, float[] shader);
}
