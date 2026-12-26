package axrb.test.platform;

import static axrb.test.platform.MainActivity.fails;
import static axrb.test.platform.MainActivity.same;

import android.os.PersistableBundle;
import java.io.ByteArrayInputStream;
import java.io.ByteArrayOutputStream;
import java.io.IOException;
import java.util.Arrays;

/** The text form of a PersistableBundle, in which apps keep one in a file. The wanted texts are Android 16's. */
final class BundleStreams {
    private BundleStreams() {}

    static void run() throws Exception {
        same(text(new PersistableBundle()), "<bundle />");
        final PersistableBundle one = new PersistableBundle();
        one.putString("a \"<&>\n", "text <&>\"'\u00e4\ud83d\ude00\r\n ]]>\u0001");
        same(text(one), "<bundle>~<string name=\"a &quot;&lt;&amp;&gt;&#10;\">text &lt;&amp;&gt;&quot;'\u00e4\ud83d\ude00&#13;&#10; ]]&gt;&#1;</string>~</bundle>");
        same(read(write(one)).getString("a \"<&>\n"), one.getString("a \"<&>\n"));
        final PersistableBundle two = new PersistableBundle();
        two.putIntArray("i", new int[] {1, -2});
        same(text(two), "<bundle>~<int-array name=\"i\" num=\"2\">~<item value=\"1\" />~<item value=\"-2\" />~</int-array>~</bundle>");
        final PersistableBundle three = new PersistableBundle();
        three.putPersistableBundle("b", new PersistableBundle());
        same(text(three), "<bundle>~<pbundle_as_map name=\"b\" />~</bundle>");

        final PersistableBundle all = new PersistableBundle();
        all.putInt("int", Integer.MIN_VALUE);
        all.putLong("long", Long.MAX_VALUE);
        all.putDouble("double", 0.1);
        all.putDouble("nan", Double.NaN);
        all.putBoolean("boolean", true);
        all.putString("nothing", null);
        all.putString("empty", "");
        all.putIntArray("ints", new int[0]);
        all.putLongArray("longs", new long[] {1L << 40});
        all.putDoubleArray("doubles", new double[] {-1e300, 2});
        all.putBooleanArray("booleans", new boolean[] {false, true});
        all.putStringArray("strings", new String[] {"", " a\tb ", "\""});
        all.putPersistableBundle("one", one);
        three.putPersistableBundle("b", two);
        all.putPersistableBundle("three", three);
        final PersistableBundle back = read(write(all));
        same(back.keySet(), all.keySet());
        same(back.getInt("int") + " " + back.getLong("long") + " " + back.getDouble("double") + " " + back.getDouble("nan") + " " + back.getBoolean("boolean") + " "
                + back.getString("nothing", "default") + " <" + back.getString("empty") + ">", "-2147483648 9223372036854775807 0.1 NaN true default <>");
        same(Arrays.toString(back.getIntArray("ints")) + Arrays.toString(back.getLongArray("longs")) + Arrays.toString(back.getDoubleArray("doubles"))
                + Arrays.toString(back.getBooleanArray("booleans")) + Arrays.toString(back.getStringArray("strings")),
                "[][1099511627776][-1.0E300, 2.0][false, true][,  a\tb , \"]");
        same(text(back.getPersistableBundle("one")), text(one));
        same(Arrays.toString(back.getPersistableBundle("three").getPersistableBundle("b").getIntArray("i")), "[1, -2]");

        // What is no bundle is an IOException and nothing else.
        for (String wrong : new String[] {"text", "<bundle><int name=\"a\" value=\"1\" />", "<bundle><int name=\"a\" /></bundle>", "<bundle><int name=\"a\" value=\"x\" /></bundle>",
                "<bundle><other name=\"a\" value=\"1\" /></bundle>", "<bundle><int-array name=\"a\" num=\"2\"><item value=\"1\" /></int-array></bundle>",
                "<bundle><int-array name=\"a\" num=\"-1\" /></bundle>", "<bundle><boolean name=\"a\" value=\"1\" /></bundle>"}) {
            fails(IOException.class, () -> read(wrong.getBytes("UTF-8")));
        }
    }

    private static byte[] write(PersistableBundle bundle) throws IOException {
        final boolean[] closed = {false};
        final ByteArrayOutputStream out = new ByteArrayOutputStream() {
            @Override
            public void close() {
                closed[0] = true;
            }
        };
        bundle.writeToStream(out);
        same(closed[0], false);
        return out.toByteArray();
    }

    private static PersistableBundle read(byte[] text) throws IOException {
        return PersistableBundle.readFromStream(new ByteArrayInputStream(text));
    }

    /** With ~ for the line ends. */
    private static String text(PersistableBundle bundle) throws IOException {
        return new String(write(bundle), "UTF-8").trim().replace('\n', '~');
    }
}
