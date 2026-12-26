package axrb.test.platform;

import static axrb.test.platform.MainActivity.same;

import android.content.Context;
import android.graphics.Bitmap;
import android.graphics.Canvas;
import android.graphics.drawable.Drawable;

/** trimPathStart, trimPathEnd and trimPathOffset of a vector's paths. */
final class Trims {
    private Trims() {}

    static void run(Context context) {
        final Drawable vector = context.getDrawable(R.drawable.trimmed);
        trimmed(vector);
        trimmed(vector.getConstantState().newDrawable());
        // The animations of a vector do not run yet. Without them a trim would hide the path for good, so it is left out.
        final String all = "10-90";
        final Bitmap whole = draw(context.getDrawable(R.drawable.trimmed_animated));
        for (int y = 10; y <= 60; y += 10) same(y + ": " + row(whole, y), y + ": " + (y == 50 ? "10-50 60-90" : all));
        same(whole.getPixel(20, 87), 0xFF0000FF);
    }

    private static void trimmed(Drawable vector) {
        final Bitmap picture = draw(vector);
        final String[] want = {"10-90", "30-70", "10-30 70-90", "", "10-30", ""};
        for (int i = 0; i < want.length; i++) same(i + ": " + row(picture, 10 * i + 10), i + ": " + want[i]);
        // Half of the outline of a rectangle, filled: a triangle.
        same(picture.getPixel(80, 75), 0xFF0000FF);
        same(picture.getPixel(20, 87), 0);
    }

    private static Bitmap draw(Drawable vector) {
        final Bitmap picture = Bitmap.createBitmap(100, 100, Bitmap.Config.ARGB_8888);
        vector.setBounds(0, 0, 100, 100);
        vector.draw(new Canvas(picture));
        return picture;
    }

    /** Where a row is red. */
    private static String row(Bitmap picture, int y) {
        final StringBuilder parts = new StringBuilder();
        int from = -1;
        for (int x = 0; x <= 100; x++) {
            final boolean red = x < 100 && picture.getPixel(x, y) == 0xFFFF0000;
            if (red && from < 0) from = x;
            if (!red && from >= 0) {
                parts.append(parts.length() > 0 ? " " : "").append(from).append('-').append(x);
                from = -1;
            }
        }
        return parts.toString();
    }
}
