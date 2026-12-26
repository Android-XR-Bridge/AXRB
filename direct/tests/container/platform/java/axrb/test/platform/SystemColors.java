package axrb.test.platform;

import static axrb.test.platform.MainActivity.same;

import android.content.Context;
import android.content.res.Configuration;
import android.content.res.Resources;
import android.graphics.Color;
import java.lang.reflect.Field;
import java.util.ArrayList;

/** The palette of the system, android.R.color.system_*, which Material themes take their colors from. */
final class SystemColors {
    private SystemColors() {}

    static void run(Context context) throws Exception {
        final Resources r = context.getResources();
        // Every one there is, under its own number and name.
        final ArrayList<String> wrong = new ArrayList<>();
        int found = 0;
        for (Field f : android.R.color.class.getFields()) {
            final int id = f.getInt(null);
            if (!f.getName().startsWith("system_") || id >>> 16 != 0x0106) continue;  // others are of a later Android version
            found++;
            try {
                context.getColor(id);
                if (!r.getResourceEntryName(id).equals(f.getName())) wrong.add(f.getName() + " is " + r.getResourceEntryName(id));
            } catch (Resources.NotFoundException e) {
                wrong.add(f.getName());
            }
        }
        same(wrong, new ArrayList<String>());
        same(found >= 65 + 90, true);

        same(context.getColor(R.color.accent), 0xff475d92);
        same(context.getColor(android.R.color.system_neutral1_0), Color.WHITE);
        same(context.getColor(android.R.color.system_neutral1_1000), Color.BLACK);
        for (String palette : new String[] {"neutral1", "neutral2", "accent1", "accent2", "accent3"}) {
            int before = 1000;
            for (int tone : new int[] {0, 10, 50, 100, 200, 300, 400, 500, 600, 700, 800, 900, 1000}) {
                final int c = color(context, "system_" + palette + "_" + tone), light = Color.red(c) + Color.green(c) + Color.blue(c);
                if (light >= before) throw new AssertionError(palette + " " + tone + " is not darker than the tone before");
                before = light;
            }
        }
        // Added in a later version than the palette: the roles of a theme, and the ones that follow the night mode.
        same(color(context, "system_primary_light"), context.getColor(android.R.color.system_accent1_600));
        same(color(context, "system_on_primary_dark"), context.getColor(android.R.color.system_accent1_800));
        same(color(context, "system_outline_disabled") & 0xffffff, color(context, "system_outline_light") & 0xffffff);
        final Configuration day = new Configuration(r.getConfiguration()), night = new Configuration(day);
        night.uiMode = night.uiMode & ~Configuration.UI_MODE_NIGHT_MASK | Configuration.UI_MODE_NIGHT_YES;
        r.updateConfiguration(night, r.getDisplayMetrics());
        try {
            same(color(context, "system_outline_disabled") & 0xffffff, color(context, "system_outline_dark") & 0xffffff);
        } finally {
            r.updateConfiguration(day, r.getDisplayMetrics());
        }
    }

    private static int color(Context context, String name) {
        return context.getColor(context.getResources().getIdentifier(name, "color", "android"));
    }
}
