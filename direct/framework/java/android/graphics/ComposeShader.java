package android.graphics;

/** Two shaders, of which the second is drawn on the first with a mode. Canvas makes a picture of both. */
public class ComposeShader extends Shader {
    private final Shader mBelow, mAbove;
    private final Xfermode mMode;

    public ComposeShader(Shader shaderA, Shader shaderB, Xfermode mode) {
        if (shaderA == null || shaderB == null) throw new IllegalArgumentException("Shader parameters must not be null");
        mBelow = shaderA;
        mAbove = shaderB;
        mMode = mode;
    }

    public ComposeShader(Shader shaderA, Shader shaderB, PorterDuff.Mode mode) {
        this(shaderA, shaderB, new PorterDuffXfermode(mode));
    }

    public ComposeShader(Shader shaderA, Shader shaderB, BlendMode blendMode) {
        this(shaderA, shaderB, blendMode.getXfermode());
    }

    @Override
    boolean needsPicture() {
        return true;
    }

    @Override
    Bitmap picture(Matrix matrix, int left, int top, int width, int height) {
        final Bitmap picture = Bitmap.createBitmap(width, height, Bitmap.Config.ARGB_8888);
        final Canvas canvas = new Canvas(picture);
        canvas.translate(-left, -top);
        canvas.concat(matrix);
        final Matrix local = new Matrix();
        if (getLocalMatrix(local)) canvas.concat(local);
        final Paint paint = new Paint();
        paint.setShader(mBelow);
        canvas.drawPaint(paint);
        paint.setShader(mAbove);
        paint.setXfermode(mMode);
        canvas.drawPaint(paint);
        return picture;
    }
}
