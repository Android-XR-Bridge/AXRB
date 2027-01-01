package android.os;

import com.axrb.runtime.Scripts;
import java.util.ArrayList;
import java.util.Arrays;
import java.util.Collection;
import java.util.Collections;
import java.util.Locale;

/** An ordered list of locales, the one that is wanted most first. Each is in it once. */
public final class LocaleList implements Parcelable {
    private static final LocaleList EMPTY = new LocaleList();
    private static final Locale ENGLISH = Locale.forLanguageTag("en-Latn");

    // What setDefault got, and the default list as of Locale.getDefault() being sDefaultLocale.
    private static LocaleList sSet;
    private static LocaleList sDefault;
    private static LocaleList sAdjusted;
    private static Locale sDefaultLocale;

    private final Locale[] mList;

    public LocaleList(Locale... list) {
        final ArrayList<Locale> once = new ArrayList<Locale>();
        for (int i = 0; i < list.length; i++) {
            if (list[i] == null) throw new NullPointerException("list[" + i + "] is null");
            if (!once.contains(list[i])) once.add(list[i]);
        }
        mList = once.toArray(new Locale[0]);
    }

    /** With top before the others; hidden on Android. */
    public LocaleList(Locale top, LocaleList others) {
        this(before(top, others));
    }

    private static Locale[] before(Locale top, LocaleList others) {
        final ArrayList<Locale> all = new ArrayList<Locale>();
        all.add(top);
        if (others != null) Collections.addAll(all, others.mList);
        return all.toArray(new Locale[0]);
    }

    /** What setDefault set last, with Locale.getDefault() first in case that was changed since. */
    public static LocaleList getDefault() {
        synchronized (EMPTY) {
            final Locale locale = Locale.getDefault();
            if (!locale.equals(sDefaultLocale)) {
                sDefaultLocale = locale;
                if (sDefault == null || !locale.equals(sDefault.get(0))) sDefault = sAdjusted = new LocaleList(locale, sSet);
            }
            return sDefault;
        }
    }

    /** The default list with the locale first that was chosen of it. */
    public static LocaleList getAdjustedDefault() {
        synchronized (EMPTY) {
            getDefault();
            return sAdjusted;
        }
    }

    public static void setDefault(LocaleList locales) {
        setDefault(locales, 0);
    }

    /** Hidden: of the list, the locale at index is the one the app has texts for. */
    public static void setDefault(LocaleList locales, int index) {
        if (locales == null) throw new NullPointerException("locales is null");
        if (locales.isEmpty()) throw new IllegalArgumentException("locales is empty");
        synchronized (EMPTY) {
            sDefaultLocale = locales.get(index);
            // The PC may write numbers in another way than its language does; that stays while the language stays.
            if (!sDefaultLocale.equals(Locale.getDefault())) Locale.setDefault(sDefaultLocale);
            sSet = sDefault = locales;
            sAdjusted = index == 0 ? locales : new LocaleList(sDefaultLocale, locales);
        }
    }

    public static LocaleList getEmptyLocaleList() {
        return EMPTY;
    }

    public static LocaleList forLanguageTags(String list) {
        if (list == null || list.isEmpty()) return getEmptyLocaleList();
        String[] tags = list.split(",");
        Locale[] locales = new Locale[tags.length];
        for (int i = 0; i < tags.length; i++) locales[i] = Locale.forLanguageTag(tags[i]);
        return new LocaleList(locales);
    }

    /** Whether someone who wants desired can read supported: the language and the script are the same. */
    public static boolean matchesLanguageAndScript(Locale supported, Locale desired) {
        if (supported.equals(desired)) return true;
        if (!supported.getLanguage().equals(desired.getLanguage())) return false;
        if (isPseudoLocale(supported) || isPseudoLocale(desired)) return false;
        return Scripts.same(supported, desired);
    }

    /** One of the two made-up locales that show a developer which texts are not translated. */
    public static boolean isPseudoLocale(Locale locale) {
        final String tag = locale == null ? "" : locale.toLanguageTag();
        return tag.equals("en-XA") || tag.equals("ar-XB");
    }

    /** Which of this list comes first among those that the app has texts for; the first if it has them for none. */
    public Locale getFirstMatch(String[] supportedLocales) {
        return get(getFirstMatchIndex(supportedLocales));
    }

    /** Hidden. */
    public int getFirstMatchIndex(String[] supportedLocales) {
        return firstMatch(Arrays.asList(supportedLocales), false);
    }

    /** Hidden: as getFirstMatchIndex, for an app whose texts without a language are English ones. */
    public int getFirstMatchIndexWithEnglishSupported(Collection<String> supportedLocales) {
        return firstMatch(supportedLocales, true);
    }

    private int firstMatch(Collection<String> supported, boolean english) {
        if (mList.length <= 1) return mList.length - 1;
        for (int i = 0; i < mList.length; i++) {
            if (english && matchesLanguageAndScript(ENGLISH, mList[i])) return i;
            for (String tag : supported) {
                if (matchesLanguageAndScript(Locale.forLanguageTag(tag), mList[i])) return i;
            }
        }
        return 0;
    }

    public Locale get(int index) {
        return index >= 0 && index < mList.length ? mList[index] : null;
    }

    public boolean isEmpty() {
        return mList.length == 0;
    }

    public int size() {
        return mList.length;
    }

    public int indexOf(Locale locale) {
        for (int i = 0; i < mList.length; i++) {
            if (mList[i].equals(locale)) return i;
        }
        return -1;
    }

    public String toLanguageTags() {
        StringBuilder sb = new StringBuilder();
        for (int i = 0; i < mList.length; i++) {
            if (i > 0) sb.append(',');
            sb.append(mList[i].toLanguageTag());
        }
        return sb.toString();
    }

    @Override
    public boolean equals(Object other) {
        return other instanceof LocaleList && Arrays.equals(mList, ((LocaleList) other).mList);
    }

    @Override
    public int hashCode() {
        return Arrays.hashCode(mList);
    }

    /** As Android prints it: [de_DE,en_US]. */
    @Override
    public String toString() {
        return Arrays.toString(mList).replace(", ", ",");
    }

    public static final Parcelable.Creator<LocaleList> CREATOR = new Parcelable.Creator<LocaleList>() {
        @Override
        public LocaleList createFromParcel(Parcel in) {
            return forLanguageTags(in.readString());
        }

        @Override
        public LocaleList[] newArray(int size) {
            return new LocaleList[size];
        }
    };

    @Override
    public int describeContents() {
        return 0;
    }

    @Override
    public void writeToParcel(Parcel out, int flags) {
        out.writeString(toLanguageTags());
    }
}
