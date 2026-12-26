package android.content.res;

import android.content.pm.ActivityInfo;
import android.os.LocaleList;
import android.os.Parcel;
import android.os.Parcelable;
import android.text.TextUtils;
import java.util.Locale;

/**
 * The device configuration resources are selected for. A field that is undefined says nothing, as all of them do in a new
 * object: updateFrom leaves such a field as it is, which is how one configuration is laid over another.
 */
public final class Configuration implements Comparable<Configuration>, Parcelable {
    public static final int ORIENTATION_UNDEFINED = 0;
    public static final int ORIENTATION_PORTRAIT = 1;
    public static final int ORIENTATION_LANDSCAPE = 2;

    public static final int UI_MODE_TYPE_MASK = 0x0f;
    public static final int UI_MODE_TYPE_UNDEFINED = 0x00;
    public static final int UI_MODE_TYPE_NORMAL = 0x01;
    public static final int UI_MODE_TYPE_DESK = 0x02;
    public static final int UI_MODE_TYPE_CAR = 0x03;
    public static final int UI_MODE_TYPE_TELEVISION = 0x04;
    public static final int UI_MODE_TYPE_APPLIANCE = 0x05;
    public static final int UI_MODE_TYPE_WATCH = 0x06;
    public static final int UI_MODE_TYPE_VR_HEADSET = 0x07;
    public static final int UI_MODE_NIGHT_MASK = 0x30;
    public static final int UI_MODE_NIGHT_UNDEFINED = 0x00;
    public static final int UI_MODE_NIGHT_NO = 0x10;
    public static final int UI_MODE_NIGHT_YES = 0x20;

    public static final int SCREENLAYOUT_SIZE_MASK = 0x0f;
    public static final int SCREENLAYOUT_SIZE_UNDEFINED = 0x00;
    public static final int SCREENLAYOUT_SIZE_SMALL = 0x01;
    public static final int SCREENLAYOUT_SIZE_NORMAL = 0x02;
    public static final int SCREENLAYOUT_SIZE_LARGE = 0x03;
    public static final int SCREENLAYOUT_SIZE_XLARGE = 0x04;
    public static final int SCREENLAYOUT_LONG_MASK = 0x30;
    public static final int SCREENLAYOUT_LONG_UNDEFINED = 0x00;
    public static final int SCREENLAYOUT_LONG_NO = 0x10;
    public static final int SCREENLAYOUT_LONG_YES = 0x20;
    public static final int SCREENLAYOUT_LAYOUTDIR_MASK = 0xC0;
    public static final int SCREENLAYOUT_LAYOUTDIR_SHIFT = 6;
    public static final int SCREENLAYOUT_LAYOUTDIR_UNDEFINED = 0x00;
    public static final int SCREENLAYOUT_LAYOUTDIR_LTR = 0x01 << SCREENLAYOUT_LAYOUTDIR_SHIFT;
    public static final int SCREENLAYOUT_LAYOUTDIR_RTL = 0x02 << SCREENLAYOUT_LAYOUTDIR_SHIFT;
    public static final int SCREENLAYOUT_ROUND_MASK = 0x300;
    public static final int SCREENLAYOUT_ROUND_NO = 0x1 << 8;
    public static final int SCREENLAYOUT_ROUND_YES = 0x2 << 8;
    public static final int SCREENLAYOUT_UNDEFINED = 0;

    public static final int TOUCHSCREEN_UNDEFINED = 0;
    public static final int TOUCHSCREEN_NOTOUCH = 1;
    public static final int TOUCHSCREEN_FINGER = 3;
    public static final int KEYBOARD_UNDEFINED = 0;
    public static final int KEYBOARD_NOKEYS = 1;
    public static final int KEYBOARD_QWERTY = 2;
    public static final int KEYBOARD_12KEY = 3;
    public static final int KEYBOARDHIDDEN_UNDEFINED = 0;
    public static final int KEYBOARDHIDDEN_NO = 1;
    public static final int KEYBOARDHIDDEN_YES = 2;
    public static final int HARDKEYBOARDHIDDEN_UNDEFINED = 0;
    public static final int HARDKEYBOARDHIDDEN_NO = 1;
    public static final int HARDKEYBOARDHIDDEN_YES = 2;
    public static final int NAVIGATION_UNDEFINED = 0;
    public static final int NAVIGATION_NONAV = 1;
    public static final int NAVIGATION_DPAD = 2;
    public static final int NAVIGATION_TRACKBALL = 3;
    public static final int NAVIGATION_WHEEL = 4;
    public static final int NAVIGATIONHIDDEN_UNDEFINED = 0;
    public static final int NAVIGATIONHIDDEN_NO = 1;
    public static final int NAVIGATIONHIDDEN_YES = 2;
    public static final int SCREEN_WIDTH_DP_UNDEFINED = 0;
    public static final int SCREEN_HEIGHT_DP_UNDEFINED = 0;
    public static final int SMALLEST_SCREEN_WIDTH_DP_UNDEFINED = 0;
    public static final int DENSITY_DPI_UNDEFINED = 0;
    public static final int COLOR_MODE_UNDEFINED = 0;
    public static final int COLOR_MODE_WIDE_COLOR_GAMUT_MASK = 0x3;
    public static final int COLOR_MODE_WIDE_COLOR_GAMUT_NO = 0x1;
    public static final int COLOR_MODE_WIDE_COLOR_GAMUT_YES = 0x2;
    public static final int COLOR_MODE_HDR_MASK = 0xc;
    public static final int COLOR_MODE_HDR_NO = 0x4;
    public static final int COLOR_MODE_HDR_YES = 0x8;
    public static final int FONT_WEIGHT_ADJUSTMENT_UNDEFINED = Integer.MAX_VALUE;
    public static final int GRAMMATICAL_GENDER_NOT_SPECIFIED = 0;

    private static final int GRAMMATICAL_GENDER_UNDEFINED = -1;

    /** 0 in a new object: undefined. */
    public float fontScale;
    public int mcc;
    public int mnc;
    /** The first of getLocales(). An app may set it, which replaces the list. */
    @Deprecated
    public Locale locale;
    public int orientation;
    public int uiMode;
    public int screenLayout;
    public int screenWidthDp;
    public int screenHeightDp;
    public int smallestScreenWidthDp;
    public int densityDpi;
    public int touchscreen;
    public int keyboard;
    public int keyboardHidden;
    public int hardKeyboardHidden;
    public int navigation;
    public int navigationHidden;
    public int colorMode;
    public int fontWeightAdjustment = FONT_WEIGHT_ADJUSTMENT_UNDEFINED;

    private LocaleList mLocaleList = LocaleList.getEmptyLocaleList();
    private int mGrammaticalGender = GRAMMATICAL_GENDER_UNDEFINED;

    public Configuration() {}

    public Configuration(Configuration o) {
        setTo(o);
    }

    public void setTo(Configuration o) {
        fontScale = o.fontScale;
        mcc = o.mcc;
        mnc = o.mnc;
        locale = o.locale;
        mLocaleList = o.locales();
        orientation = o.orientation;
        uiMode = o.uiMode;
        screenLayout = o.screenLayout;
        screenWidthDp = o.screenWidthDp;
        screenHeightDp = o.screenHeightDp;
        smallestScreenWidthDp = o.smallestScreenWidthDp;
        densityDpi = o.densityDpi;
        touchscreen = o.touchscreen;
        keyboard = o.keyboard;
        keyboardHidden = o.keyboardHidden;
        hardKeyboardHidden = o.hardKeyboardHidden;
        navigation = o.navigation;
        navigationHidden = o.navigationHidden;
        colorMode = o.colorMode;
        fontWeightAdjustment = o.fontWeightAdjustment;
        mGrammaticalGender = o.mGrammaticalGender;
    }

    /** Everything undefined, but for the size of text. */
    public void setToDefaults() {
        setTo(new Configuration());
        fontScale = 1;
    }

    /** The list, after a locale that the app may have put into the field. */
    private LocaleList locales() {
        if (locale == null ? !mLocaleList.isEmpty() : !locale.equals(mLocaleList.get(0))) {
            mLocaleList = locale == null ? LocaleList.getEmptyLocaleList() : new LocaleList(locale);
        }
        return mLocaleList;
    }

    public LocaleList getLocales() {
        return locales();
    }

    public void setLocales(LocaleList locales) {
        mLocaleList = locales == null ? LocaleList.getEmptyLocaleList() : locales;
        locale = mLocaleList.get(0);
        setLayoutDirection(locale);
    }

    public void setLocale(Locale loc) {
        setLocales(loc == null ? null : new LocaleList(loc));
    }

    public int getLayoutDirection() {
        return (screenLayout & SCREENLAYOUT_LAYOUTDIR_MASK) == SCREENLAYOUT_LAYOUTDIR_RTL ? 1 : 0;
    }

    public void setLayoutDirection(Locale loc) {
        screenLayout = (screenLayout & ~SCREENLAYOUT_LAYOUTDIR_MASK)
                | (TextUtils.getLayoutDirectionFromLocale(loc) == 0 ? SCREENLAYOUT_LAYOUTDIR_LTR : SCREENLAYOUT_LAYOUTDIR_RTL);
    }

    public int getGrammaticalGender() {
        return Math.max(mGrammaticalGender, GRAMMATICAL_GENDER_NOT_SPECIFIED);
    }

    public boolean isLayoutSizeAtLeast(int size) {
        int cur = screenLayout & SCREENLAYOUT_SIZE_MASK;
        if (cur == SCREENLAYOUT_SIZE_UNDEFINED) return false;
        return cur >= size;
    }

    public boolean isScreenRound() {
        return (screenLayout & SCREENLAYOUT_ROUND_MASK) == SCREENLAYOUT_ROUND_YES;
    }

    public boolean isNightModeActive() {
        return (uiMode & UI_MODE_NIGHT_MASK) == UI_MODE_NIGHT_YES;
    }

    /** Which fields that delta defines are other ones here, as ActivityInfo.CONFIG_ flags. */
    public int diff(Configuration delta) {
        final int layout = delta.screenLayout & ~SCREENLAYOUT_LAYOUTDIR_MASK;
        final int direction = delta.screenLayout & SCREENLAYOUT_LAYOUTDIR_MASK;
        int changed = new Configuration(this).updateFrom(delta)
                & ~(ActivityInfo.CONFIG_LAYOUT_DIRECTION | ActivityInfo.CONFIG_SCREEN_LAYOUT);
        if ((changed & ActivityInfo.CONFIG_LOCALE) != 0 || differs(screenLayout & SCREENLAYOUT_LAYOUTDIR_MASK, direction)) {
            changed |= ActivityInfo.CONFIG_LAYOUT_DIRECTION;
        }
        if (differs(screenLayout & ~SCREENLAYOUT_LAYOUTDIR_MASK, layout)) changed |= ActivityInfo.CONFIG_SCREEN_LAYOUT;
        return changed;
    }

    /** Takes over what delta defines. Returns what that changed, as ActivityInfo.CONFIG_ flags. */
    public int updateFrom(Configuration delta) {
        int changed = 0;
        if (delta.fontScale > 0 && fontScale != delta.fontScale) {
            fontScale = delta.fontScale;
            changed |= ActivityInfo.CONFIG_FONT_SCALE;
        }
        final LocaleList wanted = delta.locales();
        if (!wanted.isEmpty() && !locales().equals(wanted)) {
            changed |= ActivityInfo.CONFIG_LOCALE;
            if (!wanted.get(0).equals(locale)) {
                changed |= ActivityInfo.CONFIG_LAYOUT_DIRECTION;
                setLayoutDirection(wanted.get(0));
            }
            mLocaleList = wanted;
            locale = wanted.get(0);
        }
        final int direction = part(screenLayout, delta.screenLayout, SCREENLAYOUT_LAYOUTDIR_MASK);
        if (direction != screenLayout) changed |= ActivityInfo.CONFIG_LAYOUT_DIRECTION;
        int layout = part(direction, delta.screenLayout, SCREENLAYOUT_SIZE_MASK);
        layout = part(layout, delta.screenLayout, SCREENLAYOUT_LONG_MASK);
        layout = part(layout, delta.screenLayout, SCREENLAYOUT_ROUND_MASK);
        if (layout != direction) changed |= ActivityInfo.CONFIG_SCREEN_LAYOUT;
        screenLayout = layout;
        final int color = part(part(colorMode, delta.colorMode, COLOR_MODE_WIDE_COLOR_GAMUT_MASK), delta.colorMode,
                COLOR_MODE_HDR_MASK);
        if (color != colorMode) changed |= ActivityInfo.CONFIG_COLOR_MODE;
        colorMode = color;
        if (differs(uiMode, delta.uiMode)) changed |= ActivityInfo.CONFIG_UI_MODE;
        uiMode = part(part(uiMode, delta.uiMode, UI_MODE_TYPE_MASK), delta.uiMode, UI_MODE_NIGHT_MASK);

        if (differs(mcc, delta.mcc)) changed |= ActivityInfo.CONFIG_MCC;
        mcc = defined(mcc, delta.mcc);
        if (differs(mnc, delta.mnc)) changed |= ActivityInfo.CONFIG_MNC;
        mnc = defined(mnc, delta.mnc);
        if (differs(touchscreen, delta.touchscreen)) changed |= ActivityInfo.CONFIG_TOUCHSCREEN;
        touchscreen = defined(touchscreen, delta.touchscreen);
        if (differs(keyboard, delta.keyboard)) changed |= ActivityInfo.CONFIG_KEYBOARD;
        keyboard = defined(keyboard, delta.keyboard);
        if (differs(keyboardHidden, delta.keyboardHidden) || differs(hardKeyboardHidden, delta.hardKeyboardHidden)
                || differs(navigationHidden, delta.navigationHidden)) {
            changed |= ActivityInfo.CONFIG_KEYBOARD_HIDDEN;
        }
        keyboardHidden = defined(keyboardHidden, delta.keyboardHidden);
        hardKeyboardHidden = defined(hardKeyboardHidden, delta.hardKeyboardHidden);
        navigationHidden = defined(navigationHidden, delta.navigationHidden);
        if (differs(navigation, delta.navigation)) changed |= ActivityInfo.CONFIG_NAVIGATION;
        navigation = defined(navigation, delta.navigation);
        if (differs(orientation, delta.orientation)) changed |= ActivityInfo.CONFIG_ORIENTATION;
        orientation = defined(orientation, delta.orientation);
        if (differs(screenWidthDp, delta.screenWidthDp) || differs(screenHeightDp, delta.screenHeightDp)) {
            changed |= ActivityInfo.CONFIG_SCREEN_SIZE;
        }
        screenWidthDp = defined(screenWidthDp, delta.screenWidthDp);
        screenHeightDp = defined(screenHeightDp, delta.screenHeightDp);
        if (differs(smallestScreenWidthDp, delta.smallestScreenWidthDp)) changed |= ActivityInfo.CONFIG_SMALLEST_SCREEN_SIZE;
        smallestScreenWidthDp = defined(smallestScreenWidthDp, delta.smallestScreenWidthDp);
        if (differs(densityDpi, delta.densityDpi)) changed |= ActivityInfo.CONFIG_DENSITY;
        densityDpi = defined(densityDpi, delta.densityDpi);
        if (delta.fontWeightAdjustment != FONT_WEIGHT_ADJUSTMENT_UNDEFINED && fontWeightAdjustment != delta.fontWeightAdjustment) {
            fontWeightAdjustment = delta.fontWeightAdjustment;
            changed |= ActivityInfo.CONFIG_FONT_WEIGHT_ADJUSTMENT;
        }
        if (delta.mGrammaticalGender != GRAMMATICAL_GENDER_UNDEFINED && mGrammaticalGender != delta.mGrammaticalGender) {
            mGrammaticalGender = delta.mGrammaticalGender;
            changed |= ActivityInfo.CONFIG_GRAMMATICAL_GENDER;
        }
        return changed;
    }

    private static int defined(int value, int delta) {
        return delta != 0 ? delta : value;
    }

    private static boolean differs(int value, int delta) {
        return delta != 0 && delta != value;
    }

    /** The value with the bits of mask from delta, if delta has any there. */
    private static int part(int value, int delta, int mask) {
        return (delta & mask) != 0 ? value & ~mask | delta & mask : value;
    }

    /** Whether resources that depend on interestingChanges have to be loaded again. */
    public static boolean needNewResources(int configChanges, int interestingChanges) {
        return (configChanges & (interestingChanges | ActivityInfo.CONFIG_ASSETS_PATHS | ActivityInfo.CONFIG_FONT_SCALE)) != 0;
    }

    @Override
    public int compareTo(Configuration o) {
        int n = Float.compare(fontScale, o.fontScale);
        if (n == 0) n = compare(mcc, o.mcc, mnc, o.mnc);
        if (n == 0) n = compare(locales().isEmpty() ? 1 : 0, o.locales().isEmpty() ? 1 : 0);
        if (n == 0) n = locales().toLanguageTags().compareTo(o.locales().toLanguageTags());
        if (n == 0) n = compare(mGrammaticalGender, o.mGrammaticalGender, touchscreen, o.touchscreen, keyboard, o.keyboard,
                keyboardHidden, o.keyboardHidden, hardKeyboardHidden, o.hardKeyboardHidden, navigation, o.navigation,
                navigationHidden, o.navigationHidden, orientation, o.orientation, colorMode, o.colorMode,
                screenLayout, o.screenLayout, uiMode, o.uiMode, screenWidthDp, o.screenWidthDp,
                screenHeightDp, o.screenHeightDp, smallestScreenWidthDp, o.smallestScreenWidthDp, densityDpi, o.densityDpi,
                fontWeightAdjustment, o.fontWeightAdjustment);
        return n;
    }

    /** Of pairs, the first that differs. */
    private static int compare(int... pairs) {
        for (int i = 0; i < pairs.length; i += 2) {
            if (pairs[i] != pairs[i + 1]) return pairs[i] < pairs[i + 1] ? -1 : 1;
        }
        return 0;
    }

    @Override
    public boolean equals(Object o) {
        return o instanceof Configuration && equals((Configuration) o);
    }

    /** An overload of its own in Android's API: apps are compiled against it. */
    public boolean equals(Configuration o) {
        return o != null && compareTo(o) == 0;
    }

    @Override
    public int hashCode() {
        return ((locales().hashCode() * 31 + orientation) * 31 + uiMode) * 31 + screenWidthDp * 17 + screenHeightDp + densityDpi;
    }

    @Override
    public String toString() {
        return "{" + fontScale + " " + locales() + (getLayoutDirection() != 0 ? " ldrtl" : "") + " sw" + smallestScreenWidthDp + "dp w" + screenWidthDp + "dp h"
                + screenHeightDp + "dp " + densityDpi + "dpi " + (orientation == ORIENTATION_LANDSCAPE ? "land" : "port")
                + ((uiMode & UI_MODE_NIGHT_MASK) == UI_MODE_NIGHT_YES ? " night" : "") + "}";
    }

    public static final Parcelable.Creator<Configuration> CREATOR = new Parcelable.Creator<Configuration>() {
        @Override
        public Configuration createFromParcel(Parcel in) {
            final Configuration c = new Configuration();
            c.readFromParcel(in);
            return c;
        }

        @Override
        public Configuration[] newArray(int size) {
            return new Configuration[size];
        }
    };

    @Override
    public int describeContents() {
        return 0;
    }

    @Override
    public void writeToParcel(Parcel out, int flags) {
        out.writeFloat(fontScale);
        out.writeInt(mcc);
        out.writeInt(mnc);
        out.writeInt(orientation);
        out.writeInt(uiMode);
        out.writeInt(screenLayout);
        out.writeInt(screenWidthDp);
        out.writeInt(screenHeightDp);
        out.writeInt(smallestScreenWidthDp);
        out.writeInt(densityDpi);
        out.writeInt(touchscreen);
        out.writeInt(keyboard);
        out.writeInt(keyboardHidden);
        out.writeInt(hardKeyboardHidden);
        out.writeInt(navigation);
        out.writeInt(navigationHidden);
        out.writeInt(colorMode);
        out.writeInt(fontWeightAdjustment);
        out.writeInt(mGrammaticalGender);
        out.writeString(locales().toLanguageTags());
    }

    public void readFromParcel(Parcel in) {
        fontScale = in.readFloat();
        mcc = in.readInt();
        mnc = in.readInt();
        orientation = in.readInt();
        uiMode = in.readInt();
        screenLayout = in.readInt();
        screenWidthDp = in.readInt();
        screenHeightDp = in.readInt();
        smallestScreenWidthDp = in.readInt();
        densityDpi = in.readInt();
        touchscreen = in.readInt();
        keyboard = in.readInt();
        keyboardHidden = in.readInt();
        hardKeyboardHidden = in.readInt();
        navigation = in.readInt();
        navigationHidden = in.readInt();
        colorMode = in.readInt();
        fontWeightAdjustment = in.readInt();
        mGrammaticalGender = in.readInt();
        mLocaleList = LocaleList.forLanguageTags(in.readString());
        locale = mLocaleList.get(0);
    }
}
