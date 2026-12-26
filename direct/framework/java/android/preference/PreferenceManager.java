package android.preference;

import android.content.Context;
import android.content.SharedPreferences;
import android.content.res.TypedArray;
import android.content.res.XmlResourceParser;
import android.util.AttributeSet;
import android.util.Log;
import java.io.IOException;
import java.util.HashSet;
import java.util.Set;
import org.xmlpull.v1.XmlPullParser;
import org.xmlpull.v1.XmlPullParserException;

/**
 * An app's default preferences, and the default values its settings screen
 * declares. There is no settings screen itself: the Preference classes have
 * only their signatures here.
 */
public class PreferenceManager {
    public static final String KEY_HAS_SET_DEFAULT_VALUES = "_has_set_default_values";

    private static final int[] ATTRIBUTES = {android.R.attr.key, android.R.attr.defaultValue, android.R.attr.persistent};

    PreferenceManager() {}

    public static SharedPreferences getDefaultSharedPreferences(Context context) {
        return context.getSharedPreferences(getDefaultSharedPreferencesName(context), Context.MODE_PRIVATE);
    }

    public static String getDefaultSharedPreferencesName(Context context) {
        return context.getPackageName() + "_preferences";
    }

    public static void setDefaultValues(Context context, int resId, boolean readAgain) {
        setDefaultValues(context, getDefaultSharedPreferencesName(context), Context.MODE_PRIVATE, resId, readAgain);
    }

    /** Writes the defaults of the settings `resId` describes, except where a value is stored already. */
    public static void setDefaultValues(Context context, String sharedPreferencesName, int sharedPreferencesMode, int resId, boolean readAgain) {
        final SharedPreferences done = context.getSharedPreferences(KEY_HAS_SET_DEFAULT_VALUES, Context.MODE_PRIVATE);
        if (!readAgain && done.getBoolean(KEY_HAS_SET_DEFAULT_VALUES, false)) return;
        final SharedPreferences stored = context.getSharedPreferences(sharedPreferencesName, sharedPreferencesMode);
        final SharedPreferences.Editor editor = stored.edit();
        try (XmlResourceParser parser = context.getResources().getXml(resId)) {
            for (int event = parser.next(); event != XmlPullParser.END_DOCUMENT; event = parser.next()) {
                if (event == XmlPullParser.START_TAG) setDefaultValue(context, parser.getName(), parser, stored, editor);
            }
        } catch (XmlPullParserException | IOException e) {
            throw new RuntimeException("cannot read the preferences in " + context.getResources().getResourceName(resId), e);
        }
        editor.apply();
        done.edit().putBoolean(KEY_HAS_SET_DEFAULT_VALUES, true).apply();
    }

    private static void setDefaultValue(Context context, String tag, AttributeSet attributes, SharedPreferences stored, SharedPreferences.Editor editor) {
        final TypedArray a = context.obtainStyledAttributes(attributes, ATTRIBUTES);
        try {
            final String key = a.getString(0);
            if (key == null || key.isEmpty() || !a.hasValue(1) || !a.getBoolean(2, true) || stored.contains(key)) return;
            // The type of the value is the preference's.
            switch (kind(tag, context.getClassLoader())) {
                case "TwoStatePreference":
                    editor.putBoolean(key, a.getBoolean(1, false));
                    break;
                case "EditTextPreference":
                case "ListPreference":
                case "RingtonePreference":
                    editor.putString(key, a.getString(1));
                    break;
                case "MultiSelectListPreference":
                    final Set<String> values = new HashSet<String>();
                    for (CharSequence value : a.getTextArray(1)) values.add(value.toString());
                    editor.putStringSet(key, values);
                    break;
                default:
                    Log.w("AXRB", "PreferenceManager: the default value of " + key + " is not set, only <" + tag + "> itself knows its type");
            }
        } finally {
            a.recycle();
        }
    }

    /** The class of this package that the preference `tag` is or extends, and that has a value of its own. */
    private static String kind(String tag, ClassLoader loader) {
        try {
            for (Class<?> c = Class.forName(tag.indexOf('.') < 0 ? "android.preference." + tag : tag, false, loader); c != null; c = c.getSuperclass()) {
                switch (c.getName()) {
                    case "android.preference.TwoStatePreference":
                    case "android.preference.EditTextPreference":
                    case "android.preference.ListPreference":
                    case "android.preference.RingtonePreference":
                    case "android.preference.MultiSelectListPreference":
                        return c.getSimpleName();
                }
            }
        } catch (ClassNotFoundException e) {
            Log.w("AXRB", "PreferenceManager: no class for <" + tag + ">");
        }
        return "";
    }
}
