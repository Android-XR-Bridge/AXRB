package axrb.test.platform;

import static axrb.test.platform.MainActivity.fails;
import static axrb.test.platform.MainActivity.same;

import android.graphics.Color;
import android.graphics.ColorSpace;
import java.util.Arrays;

/** Colours as objects, in longs and in other colour spaces. The numbers are those of Android's own classes. */
final class Colors {
    private Colors() {}

    static void values() {
        // By this, applications pick dark or light text.
        same(Color.luminance(Color.WHITE), 1f);
        same(Color.luminance(Color.BLACK), 0f);
        near(Color.luminance(0xFF3366CC), 0.14566183f);
        near(Color.valueOf(0xFF3366CC).luminance(), 0.14566183f);

        final Color color = Color.valueOf(0x80FF4000);
        same(color.toArgb(), 0x80FF4000);
        same(color.toString(), "Color(1.0, 0.2509804, 0.0, 0.5019608, sRGB IEC61966-2.1)");
        same(color.red() + " " + color.blue() + " " + color.getComponentCount() + color.isSrgb() + color.isWideGamut(), "1.0 0.0 4truefalse");
        same(color, Color.valueOf(color.getComponents(), ColorSpace.get(ColorSpace.Named.SRGB)));
        same(color.pack(), 0x80FF400000000000L);
        same(Color.toArgb(Color.pack(0x80FF4000)), 0x80FF4000);
        same(Color.valueOf(0x80FF400000000000L), color);
        same(Color.valueOf(2f, -1f, 0.5f, 1f).toArgb(), 0xFFFF0080);
        same(new Color().toArgb(), Color.BLACK);
        same(Color.argb(0.5f, 1f, 0.25f, 0f), 0x80FF4000);
        same(Color.rgb(1f, 0.25f, 0f), 0xFFFF4000);

        final float[] hsv = new float[3];
        Color.colorToHSV(0xFF3366CC, hsv);
        same(Arrays.toString(hsv), "[220.0, 0.75, 0.8]");
        same(Color.HSVToColor(hsv), 0xFF3366CC);
        same(Color.HSVToColor(0x80, new float[] {360, 1, 1}), 0x80FF0000);
        for (int c : new int[] {0xFF123456, 0xFFFEDCBA, 0xFF00FF7F, 0xFF7F00FF, 0xFFFF007F, 0xFF808080}) {
            Color.colorToHSV(c, hsv);
            same(Color.HSVToColor(hsv), c);
        }
        fails(RuntimeException.class, () -> Color.HSVToColor(new float[2]));
    }

    static void spaces() {
        final ColorSpace srgb = ColorSpace.get(ColorSpace.Named.SRGB);
        final ColorSpace p3 = ColorSpace.get(ColorSpace.Named.DISPLAY_P3);
        same(srgb.toString(), "sRGB IEC61966-2.1 (id=0, model=RGB)");
        same(srgb.isSrgb() + " " + srgb.isWideGamut() + " " + p3.isSrgb() + " " + p3.isWideGamut(), "true false false true");
        same(ColorSpace.get(ColorSpace.Named.BT709).isWideGamut(), false);

        final Color red = Color.valueOf(Color.RED).convert(p3);
        near(red.red(), 0.91748524f);
        near(red.green(), 0.20028384f);
        near(red.blue(), 0.13857193f);
        same(red.toArgb(), Color.RED);
        // A long holds the space too.
        final long packed = red.pack();
        same(packed, Color.convert(Color.RED, p3));
        same(packed & 0x3f, 7L);
        same(Color.colorSpace(packed), p3);
        same(Color.toArgb(packed) + " " + Color.isSrgb(packed) + Color.isWideGamut(packed), Color.RED + " falsetrue");
        // What only P3 can show ends at the edge of sRGB.
        same(Color.toArgb(Color.pack(0f, 1f, 0f, 1f, p3)), Color.GREEN);
        // Another white: that of the cinema.
        final float[] white = ColorSpace.connect(srgb, ColorSpace.get(ColorSpace.Named.DCI_P3)).transform(1f, 1f, 1f);
        near(white[0], 1f);
        near(white[2], 1f);

        final ColorSpace.Rgb own = new ColorSpace.Rgb("own", new float[] {0.64f, 0.33f, 0.3f, 0.6f, 0.15f, 0.06f}, ColorSpace.ILLUMINANT_D65, 2.2);
        same(own.getId() + " " + own.isSrgb(), "-1 false");
        near(own.toLinear(0.5f, 0f, 0f)[0], 0.21763764f);
        fails(IllegalArgumentException.class, () -> Color.pack(0f, 0f, 0f, 1f, own)); // no id to put into the long
    }

    private static void near(float got, float want) {
        if (Math.abs(got - want) > 1e-5f) throw new AssertionError("got <" + got + ">, want <" + want + ">");
    }
}
