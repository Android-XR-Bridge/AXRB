package axrb.test.platform;

import static axrb.test.platform.MainActivity.fails;
import static axrb.test.platform.MainActivity.same;

import android.content.Context;
import android.content.SharedPreferences;
import android.content.UriMatcher;
import android.net.Uri;
import android.preference.PreferenceManager;
import android.preference.SwitchPreference;
import java.util.Arrays;
import java.util.HashSet;

/** PreferenceManager and UriMatcher, which many apps use before anything else. */
final class SmallClasses {
    private SmallClasses() {}

    static void preferences(Context context) {
        final SharedPreferences preferences = PreferenceManager.getDefaultSharedPreferences(context);
        same(PreferenceManager.getDefaultSharedPreferencesName(context), context.getPackageName() + "_preferences");
        same(preferences == context.getSharedPreferences(context.getPackageName() + "_preferences", Context.MODE_PRIVATE), true);
        final SharedPreferences done = context.getSharedPreferences(PreferenceManager.KEY_HAS_SET_DEFAULT_VALUES, Context.MODE_PRIVATE);
        preferences.edit().clear().putString("stored", "the player's").commit();
        done.edit().clear().commit();

        PreferenceManager.setDefaultValues(context, R.xml.preferences, false);
        same(preferences.getBoolean("sound", false), true);
        same(preferences.getBoolean("music", true), false);
        same(preferences.getBoolean("own", false), true);
        same(preferences.getString("quality", null), "high");
        same(preferences.getString("frames", null), "72");
        same(preferences.getStringSet("hands", null), new HashSet<>(Arrays.asList("left", "right")));
        same(preferences.getString("stored", null), "the player's");
        same(preferences.getAll().keySet(), new HashSet<>(Arrays.asList("sound", "music", "own", "quality", "frames", "hands", "stored")));

        // Once is enough, unless the app asks again; what is stored stays.
        preferences.edit().remove("quality").putBoolean("sound", false).commit();
        PreferenceManager.setDefaultValues(context, R.xml.preferences, false);
        same(preferences.contains("quality"), false);
        PreferenceManager.setDefaultValues(context, R.xml.preferences, true);
        same(preferences.getString("quality", null), "high");
        same(preferences.getBoolean("sound", true), false);
        PreferenceManager.setDefaultValues(context, "other", Context.MODE_PRIVATE, R.xml.preferences, true);
        same(context.getSharedPreferences("other", Context.MODE_PRIVATE).getString("frames", null), "72");
    }

    static void uris() {
        final UriMatcher matcher = new UriMatcher(UriMatcher.NO_MATCH);
        matcher.addURI("contacts", "people", 1);
        matcher.addURI("contacts", "/people/#", 2);
        matcher.addURI("contacts", "people/#/phones/*", 3);
        matcher.addURI("contacts", "people/me", 4);
        matcher.addURI("contacts", null, 5);
        matcher.addURI("*", "any/*", 6);
        matcher.addURI("files", "name/*", 7);
        matcher.addURI("files", "name/fixed/x", 8);
        final Object[][] cases = {
                {"content://contacts/people", 1}, {"content://contacts/people/", 1}, {"content://contacts/people/17", 2}, {"content://contacts/people/17a", -1},
                {"content://contacts/people/17/phones", -1}, {"content://contacts/people/17/phones/home%2Fwork", 3}, {"content://contacts/people/me", 4},
                {"content://contacts/people/17/phones/1/2", -1}, {"content://contacts", 5}, {"content://contacts/", 5}, {"content://contacts/any/x", -1},
                {"content://other/any/x", 6}, {"content://other/any", -1}, {"content://other/people", -1}, {"content://files/any/x", 6}, {"content://files/name/x", -1},
                {"content://contacts/people?limit=1#top", 1}, {"mailto:people", -1}, {"", -1},
        };
        for (Object[] c : cases) same(c[0] + " " + matcher.match(Uri.parse((String) c[0])), c[0] + " " + c[1]);
        // The patterns added first win: behind "name/*" there is no way to "name/fixed/x".
        final UriMatcher first = new UriMatcher(9);
        first.addURI("files", "name/*", 7);
        first.addURI("files", "name/fixed/x", 8);
        same(first.match(Uri.parse("content://files/name/fixed")), 7);
        same(first.match(Uri.parse("content://files/name/fixed/x")), -1);
        same(first.match(Uri.parse("")), 9);
        fails(IllegalArgumentException.class, () -> first.addURI("files", "x", -1));
    }
}

/** A preference of the app's own, named in res/xml/preferences.xml. */
class OwnSwitch extends SwitchPreference {
    OwnSwitch(Context context) {
        super(context);
    }
}
