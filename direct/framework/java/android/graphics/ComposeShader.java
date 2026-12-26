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

    /** Fills the clip. */
    void drawOn(Canvas canvas) {
        final Matrix matrix = new Matrix();
        if (getLocalMatrix(matrix)) canvas.concat(matrix);
        final Paint paint = new Paint();
        paint.setShader(mBelow);
        canvas.drawPaint(paint);
        paint.setShader(mAbove);
        paint.setXfermode(mMode);
        canvas.drawPaint(paint);
    }
}
