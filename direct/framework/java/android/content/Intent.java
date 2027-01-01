package android.content;

import android.content.pm.ActivityInfo;
import android.content.pm.PackageManager;
import android.content.pm.ResolveInfo;
import android.graphics.Rect;
import android.net.Uri;
import android.os.Bundle;
import android.os.Parcel;
import android.os.Parcelable;
import android.util.AttributeSet;
import java.io.IOException;
import java.io.Serializable;
import java.util.ArrayList;
import java.util.HashSet;
import java.util.Locale;
import java.util.Objects;
import java.util.Set;
import org.xmlpull.v1.XmlPullParser;
import org.xmlpull.v1.XmlPullParserException;

/** A description of an operation to perform: an action on data, or an explicit component. */
public class Intent implements Cloneable, Parcelable {
    public static final String ACTION_MAIN = "android.intent.action.MAIN";
    public static final String ACTION_VIEW = "android.intent.action.VIEW";
    public static final String ACTION_DEFAULT = ACTION_VIEW;
    public static final String ACTION_EDIT = "android.intent.action.EDIT";
    public static final String ACTION_INSERT = "android.intent.action.INSERT";
    public static final String ACTION_DELETE = "android.intent.action.DELETE";
    public static final String ACTION_PICK = "android.intent.action.PICK";
    public static final String ACTION_GET_CONTENT = "android.intent.action.GET_CONTENT";
    public static final String ACTION_OPEN_DOCUMENT = "android.intent.action.OPEN_DOCUMENT";
    public static final String ACTION_CREATE_DOCUMENT = "android.intent.action.CREATE_DOCUMENT";
    public static final String ACTION_SEND = "android.intent.action.SEND";
    public static final String ACTION_SEND_MULTIPLE = "android.intent.action.SEND_MULTIPLE";
    public static final String ACTION_SENDTO = "android.intent.action.SENDTO";
    public static final String ACTION_DIAL = "android.intent.action.DIAL";
    public static final String ACTION_CALL = "android.intent.action.CALL";
    public static final String ACTION_SEARCH = "android.intent.action.SEARCH";
    public static final String ACTION_WEB_SEARCH = "android.intent.action.WEB_SEARCH";
    public static final String ACTION_CHOOSER = "android.intent.action.CHOOSER";
    public static final String ACTION_ANSWER = "android.intent.action.ANSWER";
    public static final String ACTION_RUN = "android.intent.action.RUN";
    public static final String ACTION_SYNC = "android.intent.action.SYNC";
    public static final String ACTION_SET_WALLPAPER = "android.intent.action.SET_WALLPAPER";
    public static final String ACTION_APPLICATION_PREFERENCES = "android.intent.action.APPLICATION_PREFERENCES";
    public static final String ACTION_BOOT_COMPLETED = "android.intent.action.BOOT_COMPLETED";
    public static final String ACTION_SCREEN_ON = "android.intent.action.SCREEN_ON";
    public static final String ACTION_SCREEN_OFF = "android.intent.action.SCREEN_OFF";
    public static final String ACTION_TIME_TICK = "android.intent.action.TIME_TICK";
    public static final String ACTION_TIMEZONE_CHANGED = "android.intent.action.TIMEZONE_CHANGED";
    public static final String ACTION_LOCALE_CHANGED = "android.intent.action.LOCALE_CHANGED";
    public static final String ACTION_BATTERY_CHANGED = "android.intent.action.BATTERY_CHANGED";
    public static final String ACTION_CONFIGURATION_CHANGED = "android.intent.action.CONFIGURATION_CHANGED";
    public static final String ACTION_PACKAGE_ADDED = "android.intent.action.PACKAGE_ADDED";

    public static final String CATEGORY_DEFAULT = "android.intent.category.DEFAULT";
    public static final String CATEGORY_BROWSABLE = "android.intent.category.BROWSABLE";
    public static final String CATEGORY_LAUNCHER = "android.intent.category.LAUNCHER";
    public static final String CATEGORY_HOME = "android.intent.category.HOME";
    public static final String CATEGORY_INFO = "android.intent.category.INFO";
    public static final String CATEGORY_ALTERNATIVE = "android.intent.category.ALTERNATIVE";
    public static final String CATEGORY_SELECTED_ALTERNATIVE = "android.intent.category.SELECTED_ALTERNATIVE";
    public static final String CATEGORY_OPENABLE = "android.intent.category.OPENABLE";
    public static final String CATEGORY_PREFERENCE = "android.intent.category.PREFERENCE";
    public static final String CATEGORY_LEANBACK_LAUNCHER = "android.intent.category.LEANBACK_LAUNCHER";

    public static final String EXTRA_TEXT = "android.intent.extra.TEXT";
    public static final String EXTRA_HTML_TEXT = "android.intent.extra.HTML_TEXT";
    public static final String EXTRA_SUBJECT = "android.intent.extra.SUBJECT";
    public static final String EXTRA_TITLE = "android.intent.extra.TITLE";
    public static final String EXTRA_EMAIL = "android.intent.extra.EMAIL";
    public static final String EXTRA_CC = "android.intent.extra.CC";
    public static final String EXTRA_BCC = "android.intent.extra.BCC";
    public static final String EXTRA_STREAM = "android.intent.extra.STREAM";
    public static final String EXTRA_INTENT = "android.intent.extra.INTENT";
    public static final String EXTRA_INITIAL_INTENTS = "android.intent.extra.INITIAL_INTENTS";
    public static final String EXTRA_MIME_TYPES = "android.intent.extra.MIME_TYPES";
    public static final String EXTRA_ALLOW_MULTIPLE = "android.intent.extra.ALLOW_MULTIPLE";
    public static final String EXTRA_LOCAL_ONLY = "android.intent.extra.LOCAL_ONLY";
    public static final String EXTRA_PHONE_NUMBER = "android.intent.extra.PHONE_NUMBER";
    public static final String EXTRA_UID = "android.intent.extra.UID";
    public static final String EXTRA_PACKAGE_NAME = "android.intent.extra.PACKAGE_NAME";
    public static final String EXTRA_KEY_EVENT = "android.intent.extra.KEY_EVENT";
    public static final String EXTRA_REFERRER = "android.intent.extra.REFERRER";

    public static final int FLAG_GRANT_READ_URI_PERMISSION = 0x00000001;
    public static final int FLAG_GRANT_WRITE_URI_PERMISSION = 0x00000002;
    public static final int FLAG_FROM_BACKGROUND = 0x00000004;
    public static final int FLAG_DEBUG_LOG_RESOLUTION = 0x00000008;
    public static final int FLAG_EXCLUDE_STOPPED_PACKAGES = 0x00000010;
    public static final int FLAG_INCLUDE_STOPPED_PACKAGES = 0x00000020;
    public static final int FLAG_GRANT_PERSISTABLE_URI_PERMISSION = 0x00000040;
    public static final int FLAG_GRANT_PREFIX_URI_PERMISSION = 0x00000080;
    public static final int FLAG_ACTIVITY_NO_HISTORY = 0x40000000;
    public static final int FLAG_ACTIVITY_SINGLE_TOP = 0x20000000;
    public static final int FLAG_ACTIVITY_NEW_TASK = 0x10000000;
    public static final int FLAG_ACTIVITY_MULTIPLE_TASK = 0x08000000;
    public static final int FLAG_ACTIVITY_CLEAR_TOP = 0x04000000;
    public static final int FLAG_ACTIVITY_FORWARD_RESULT = 0x02000000;
    public static final int FLAG_ACTIVITY_PREVIOUS_IS_TOP = 0x01000000;
    public static final int FLAG_ACTIVITY_EXCLUDE_FROM_RECENTS = 0x00800000;
    public static final int FLAG_ACTIVITY_BROUGHT_TO_FRONT = 0x00400000;
    public static final int FLAG_ACTIVITY_RESET_TASK_IF_NEEDED = 0x00200000;
    public static final int FLAG_ACTIVITY_LAUNCHED_FROM_HISTORY = 0x00100000;
    public static final int FLAG_ACTIVITY_NEW_DOCUMENT = 0x00080000;
    public static final int FLAG_ACTIVITY_NO_USER_ACTION = 0x00040000;
    public static final int FLAG_ACTIVITY_REORDER_TO_FRONT = 0X00020000;
    public static final int FLAG_ACTIVITY_NO_ANIMATION = 0X00010000;
    public static final int FLAG_ACTIVITY_CLEAR_TASK = 0X00008000;
    public static final int FLAG_ACTIVITY_TASK_ON_HOME = 0X00004000;
    public static final int FLAG_ACTIVITY_RETAIN_IN_RECENTS = 0x00002000;
    public static final int FLAG_ACTIVITY_LAUNCH_ADJACENT = 0x00001000;
    public static final int FLAG_ACTIVITY_MATCH_EXTERNAL = 0x00000800;
    public static final int FLAG_RECEIVER_REGISTERED_ONLY = 0x40000000;
    public static final int FLAG_RECEIVER_REPLACE_PENDING = 0x20000000;
    public static final int FLAG_RECEIVER_FOREGROUND = 0x10000000;

    public static final int URI_INTENT_SCHEME = 1 << 0;
    public static final int URI_ANDROID_APP_SCHEME = 1 << 1;
    public static final int URI_ALLOW_UNSAFE = 1 << 2;

    public static final int FILL_IN_ACTION = 1 << 0;
    public static final int FILL_IN_DATA = 1 << 1;
    public static final int FILL_IN_CATEGORIES = 1 << 2;
    public static final int FILL_IN_COMPONENT = 1 << 3;
    public static final int FILL_IN_PACKAGE = 1 << 4;
    public static final int FILL_IN_SOURCE_BOUNDS = 1 << 5;
    public static final int FILL_IN_SELECTOR = 1 << 6;
    public static final int FILL_IN_CLIP_DATA = 1 << 7;
    public static final int FILL_IN_IDENTIFIER = 1 << 8;

    private static final int GRANTS = FLAG_GRANT_READ_URI_PERMISSION | FLAG_GRANT_WRITE_URI_PERMISSION
            | FLAG_GRANT_PERSISTABLE_URI_PERMISSION | FLAG_GRANT_PREFIX_URI_PERMISSION;

    private String mAction;
    private Uri mData;
    private String mType;
    private String mPackage;
    private ComponentName mComponent;
    private int mFlags;
    private HashSet<String> mCategories;
    private Bundle mExtras;
    private String mIdentifier;
    private Intent mSelector;
    private Rect mSourceBounds;
    private ClipData mClipData;

    public Intent() {}

    public Intent(Intent o) {
        this(o, true);
    }

    /** all: false for only what filterEquals compares. */
    private Intent(Intent o, boolean all) {
        mAction = o.mAction;
        mData = o.mData;
        mType = o.mType;
        mPackage = o.mPackage;
        mComponent = o.mComponent;
        mIdentifier = o.mIdentifier;
        if (o.mCategories != null) mCategories = new HashSet<String>(o.mCategories);
        if (!all) return;
        mFlags = o.mFlags;
        if (o.mExtras != null) mExtras = new Bundle(o.mExtras);
        if (o.mSelector != null) mSelector = new Intent(o.mSelector);
        if (o.mSourceBounds != null) mSourceBounds = new Rect(o.mSourceBounds);
        if (o.mClipData != null) mClipData = new ClipData(o.mClipData);
    }

    public Intent(String action) {
        mAction = action;
    }

    public Intent(String action, Uri uri) {
        mAction = action;
        mData = uri;
    }

    public Intent(Context packageContext, Class<?> cls) {
        mComponent = new ComponentName(packageContext, cls);
    }

    public Intent(String action, Uri uri, Context packageContext, Class<?> cls) {
        mAction = action;
        mData = uri;
        mComponent = new ComponentName(packageContext, cls);
    }

    public static Intent makeMainActivity(ComponentName mainActivity) {
        Intent intent = new Intent(ACTION_MAIN);
        intent.setComponent(mainActivity);
        intent.addCategory(CATEGORY_LAUNCHER);
        return intent;
    }

    public static Intent makeRestartActivityTask(ComponentName mainActivity) {
        Intent intent = makeMainActivity(mainActivity);
        intent.addFlags(FLAG_ACTIVITY_NEW_TASK | FLAG_ACTIVITY_CLEAR_TASK);
        return intent;
    }

    /** Starts the main activity of an app of a kind (CATEGORY_APP_BROWSER, ...), whatever its name is. */
    public static Intent makeMainSelectorActivity(String selectorAction, String selectorCategory) {
        Intent selector = new Intent(selectorAction);
        selector.addCategory(selectorCategory);
        Intent intent = new Intent(ACTION_MAIN);
        intent.addCategory(CATEGORY_LAUNCHER);
        intent.setSelector(selector);
        return intent;
    }

    public static Intent createChooser(Intent target, CharSequence title) {
        return createChooser(target, title, null);
    }

    public static Intent createChooser(Intent target, CharSequence title, IntentSender sender) {
        Intent intent = new Intent(ACTION_CHOOSER);
        intent.putExtra(EXTRA_INTENT, target);
        if (title != null) intent.putExtra(EXTRA_TITLE, title);
        if (sender != null) intent.putExtra("android.intent.extra.CHOOSER_RESULT_INTENT_SENDER", sender);
        // Who gets the right to read the data gets it through the chooser.
        final int grants = target.mFlags & GRANTS;
        ClipData clip = target.mClipData;
        if (clip == null && target.mData != null) {
            clip = new ClipData(null, target.mType != null ? new String[] {target.mType} : new String[0], new ClipData.Item(target.mData));
        }
        if (grants != 0 && clip != null) {
            intent.setClipData(clip);
            intent.addFlags(grants);
        }
        return intent;
    }

    @Override
    public Object clone() {
        return new Intent(this);
    }

    public Intent cloneFilter() {
        return new Intent(this, false);
    }

    // --- action, data, type ------------------------------------------------------

    public String getAction() {
        return mAction;
    }

    public Intent setAction(String action) {
        mAction = action != null ? action.intern() : null;
        return this;
    }

    public Uri getData() {
        return mData;
    }

    public String getDataString() {
        return mData != null ? mData.toString() : null;
    }

    public String getScheme() {
        return mData != null ? mData.getScheme() : null;
    }

    public Intent setData(Uri data) {
        mData = data;
        mType = null;
        return this;
    }

    public Intent setDataAndNormalize(Uri data) {
        return setData(data.normalizeScheme());
    }

    public String getType() {
        return mType;
    }

    public Intent setType(String type) {
        mData = null;
        mType = type;
        return this;
    }

    public Intent setTypeAndNormalize(String type) {
        return setType(normalizeMimeType(type));
    }

    public Intent setDataAndType(Uri data, String type) {
        mData = data;
        mType = type;
        return this;
    }

    public Intent setDataAndTypeAndNormalize(Uri data, String type) {
        return setDataAndType(data.normalizeScheme(), normalizeMimeType(type));
    }

    public static String normalizeMimeType(String type) {
        if (type == null) return null;
        type = type.trim().toLowerCase(Locale.ROOT);
        final int semicolonIndex = type.indexOf(';');
        if (semicolonIndex != -1) type = type.substring(0, semicolonIndex);
        return type;
    }

    public String resolveType(Context context) {
        return resolveType(context.getContentResolver());
    }

    /** The type, or that of the data when it belongs to a provider. */
    public String resolveType(ContentResolver resolver) {
        if (mType != null || resolver == null || mData == null || !"content".equals(mData.getScheme())) return mType;
        return resolver.getType(mData);
    }

    public String resolveTypeIfNeeded(ContentResolver resolver) {
        return mComponent != null ? mType : resolveType(resolver);
    }

    public String getIdentifier() {
        return mIdentifier;
    }

    public Intent setIdentifier(String identifier) {
        mIdentifier = identifier;
        return this;
    }

    // --- target -----------------------------------------------------------------------

    public String getPackage() {
        return mPackage;
    }

    public Intent setPackage(String packageName) {
        if (packageName != null && mSelector != null) throw new IllegalArgumentException("Can't set package name when selector is already set");
        mPackage = packageName;
        return this;
    }

    public Intent getSelector() {
        return mSelector;
    }

    /** What decides which activity is started, in place of this intent, which that activity gets. */
    public void setSelector(Intent selector) {
        if (selector == this) throw new IllegalArgumentException("Intent being set as a selector of itself");
        if (selector != null && mPackage != null) throw new IllegalArgumentException("Can't set selector when package name is already set");
        mSelector = selector;
    }

    /** Where on the screen the user pressed to start this. */
    public Rect getSourceBounds() {
        return mSourceBounds;
    }

    public void setSourceBounds(Rect r) {
        mSourceBounds = r != null ? new Rect(r) : null;
    }

    public ClipData getClipData() {
        return mClipData;
    }

    /** More data than getData has room for, with the same rights (FLAG_GRANT_READ_URI_PERMISSION). */
    public void setClipData(ClipData clip) {
        mClipData = clip;
    }

    public ComponentName getComponent() {
        return mComponent;
    }

    public Intent setComponent(ComponentName component) {
        mComponent = component;
        return this;
    }

    public Intent setClassName(String packageName, String className) {
        mComponent = new ComponentName(packageName, className);
        return this;
    }

    public Intent setClassName(Context packageContext, String className) {
        mComponent = new ComponentName(packageContext, className);
        return this;
    }

    public Intent setClass(Context packageContext, Class<?> cls) {
        mComponent = new ComponentName(packageContext, cls);
        return this;
    }

    public ComponentName resolveActivity(PackageManager pm) {
        if (mComponent != null) return mComponent;
        ResolveInfo info = pm.resolveActivity(this, PackageManager.MATCH_DEFAULT_ONLY);
        if (info != null && info.activityInfo != null) {
            return new ComponentName(info.activityInfo.applicationInfo.packageName, info.activityInfo.name);
        }
        return null;
    }

    public ActivityInfo resolveActivityInfo(PackageManager pm, int flags) {
        ResolveInfo info = pm.resolveActivity(this, flags);
        return info != null ? info.activityInfo : null;
    }

    // --- from an XML file ------------------------------------------------------------------

    /**
     * What an {@code <intent android:action="..." ...>} says, with the {@code <categories android:name="..." />} and {@code <extra>}
     * tags inside of it. The parser stands on that tag, and on its end tag afterwards.
     */
    public static Intent parseIntent(android.content.res.Resources resources, XmlPullParser parser, AttributeSet attrs)
            throws XmlPullParserException, IOException {
        final Intent intent = new Intent();
        android.content.res.TypedArray a = resources.obtainAttributes(attrs, new int[] {android.R.attr.targetPackage, android.R.attr.mimeType, android.R.attr.action,
                android.R.attr.data, android.R.attr.targetClass, android.R.attr.identifier});
        final String targetPackage = a.getString(0), data = a.getString(3), targetClass = a.getString(4);
        intent.setAction(a.getString(2));
        intent.setDataAndType(data != null ? Uri.parse(data) : null, a.getString(1));
        intent.setIdentifier(a.getString(5));
        if (targetPackage != null && targetClass != null) intent.setComponent(new ComponentName(targetPackage, targetClass));
        a.recycle();
        final int depth = parser.getDepth();
        while (android.content.res.Resources.nextInside(parser, depth)) {
            if (parser.getName().equals("categories")) {
                a = resources.obtainAttributes(attrs, new int[] {android.R.attr.name});
                if (a.getString(0) != null) intent.addCategory(a.getString(0));
                a.recycle();
            } else if (parser.getName().equals("extra")) {
                if (intent.mExtras == null) intent.mExtras = new Bundle();
                resources.parseBundleExtra("extra", attrs, intent.mExtras);
            }
        }
        return intent;
    }

    // --- flags and categories -------------------------------------------------------------

    public int getFlags() {
        return mFlags;
    }

    public Intent setFlags(int flags) {
        mFlags = flags;
        return this;
    }

    public Intent addFlags(int flags) {
        mFlags |= flags;
        return this;
    }

    public void removeFlags(int flags) {
        mFlags &= ~flags;
    }

    public Set<String> getCategories() {
        return mCategories;
    }

    public boolean hasCategory(String category) {
        return mCategories != null && mCategories.contains(category);
    }

    public Intent addCategory(String category) {
        if (mCategories == null) mCategories = new HashSet<String>();
        mCategories.add(category.intern());
        return this;
    }

    public void removeCategory(String category) {
        if (mCategories != null) {
            mCategories.remove(category);
            if (mCategories.isEmpty()) mCategories = null;
        }
    }

    // --- extras -----------------------------------------------------------------------

    public Bundle getExtras() {
        return mExtras != null ? new Bundle(mExtras) : null;
    }

    public boolean hasExtra(String name) {
        return mExtras != null && mExtras.containsKey(name);
    }

    public boolean hasFileDescriptors() {
        return false;
    }

    public void setExtrasClassLoader(ClassLoader loader) {
        if (mExtras != null) mExtras.setClassLoader(loader);
    }

    private Bundle extras() {
        if (mExtras == null) mExtras = new Bundle();
        return mExtras;
    }

    public Intent putExtras(Intent src) {
        if (src.mExtras != null) extras().putAll(src.mExtras);
        return this;
    }

    public Intent putExtras(Bundle extras) {
        extras().putAll(extras);
        return this;
    }

    public Intent replaceExtras(Intent src) {
        mExtras = src.mExtras != null ? new Bundle(src.mExtras) : null;
        return this;
    }

    public Intent replaceExtras(Bundle extras) {
        mExtras = extras != null ? new Bundle(extras) : null;
        return this;
    }

    public void removeExtra(String name) {
        if (mExtras != null) {
            mExtras.remove(name);
            if (mExtras.size() == 0) mExtras = null;
        }
    }

    public Intent putExtra(String name, boolean value) {
        extras().putBoolean(name, value);
        return this;
    }

    public Intent putExtra(String name, byte value) {
        extras().putByte(name, value);
        return this;
    }

    public Intent putExtra(String name, char value) {
        extras().putChar(name, value);
        return this;
    }

    public Intent putExtra(String name, short value) {
        extras().putShort(name, value);
        return this;
    }

    public Intent putExtra(String name, int value) {
        extras().putInt(name, value);
        return this;
    }

    public Intent putExtra(String name, long value) {
        extras().putLong(name, value);
        return this;
    }

    public Intent putExtra(String name, float value) {
        extras().putFloat(name, value);
        return this;
    }

    public Intent putExtra(String name, double value) {
        extras().putDouble(name, value);
        return this;
    }

    public Intent putExtra(String name, String value) {
        extras().putString(name, value);
        return this;
    }

    public Intent putExtra(String name, CharSequence value) {
        extras().putCharSequence(name, value);
        return this;
    }

    public Intent putExtra(String name, Parcelable value) {
        extras().putParcelable(name, value);
        return this;
    }

    public Intent putExtra(String name, Parcelable[] value) {
        extras().putParcelableArray(name, value);
        return this;
    }

    public Intent putParcelableArrayListExtra(String name, ArrayList<? extends Parcelable> value) {
        extras().putParcelableArrayList(name, value);
        return this;
    }

    public Intent putIntegerArrayListExtra(String name, ArrayList<Integer> value) {
        extras().putIntegerArrayList(name, value);
        return this;
    }

    public Intent putStringArrayListExtra(String name, ArrayList<String> value) {
        extras().putStringArrayList(name, value);
        return this;
    }

    public Intent putCharSequenceArrayListExtra(String name, ArrayList<CharSequence> value) {
        extras().putCharSequenceArrayList(name, value);
        return this;
    }

    public Intent putExtra(String name, Serializable value) {
        extras().putSerializable(name, value);
        return this;
    }

    public Intent putExtra(String name, boolean[] value) {
        extras().putBooleanArray(name, value);
        return this;
    }

    public Intent putExtra(String name, byte[] value) {
        extras().putByteArray(name, value);
        return this;
    }

    public Intent putExtra(String name, short[] value) {
        extras().putShortArray(name, value);
        return this;
    }

    public Intent putExtra(String name, char[] value) {
        extras().putCharArray(name, value);
        return this;
    }

    public Intent putExtra(String name, int[] value) {
        extras().putIntArray(name, value);
        return this;
    }

    public Intent putExtra(String name, long[] value) {
        extras().putLongArray(name, value);
        return this;
    }

    public Intent putExtra(String name, float[] value) {
        extras().putFloatArray(name, value);
        return this;
    }

    public Intent putExtra(String name, double[] value) {
        extras().putDoubleArray(name, value);
        return this;
    }

    public Intent putExtra(String name, String[] value) {
        extras().putStringArray(name, value);
        return this;
    }

    public Intent putExtra(String name, CharSequence[] value) {
        extras().putCharSequenceArray(name, value);
        return this;
    }

    public Intent putExtra(String name, Bundle value) {
        extras().putBundle(name, value);
        return this;
    }

    public boolean getBooleanExtra(String name, boolean defaultValue) {
        return mExtras == null ? defaultValue : mExtras.getBoolean(name, defaultValue);
    }

    public byte getByteExtra(String name, byte defaultValue) {
        return mExtras == null ? defaultValue : mExtras.getByte(name, defaultValue);
    }

    public short getShortExtra(String name, short defaultValue) {
        return mExtras == null ? defaultValue : mExtras.getShort(name, defaultValue);
    }

    public char getCharExtra(String name, char defaultValue) {
        return mExtras == null ? defaultValue : mExtras.getChar(name, defaultValue);
    }

    public int getIntExtra(String name, int defaultValue) {
        return mExtras == null ? defaultValue : mExtras.getInt(name, defaultValue);
    }

    public long getLongExtra(String name, long defaultValue) {
        return mExtras == null ? defaultValue : mExtras.getLong(name, defaultValue);
    }

    public float getFloatExtra(String name, float defaultValue) {
        return mExtras == null ? defaultValue : mExtras.getFloat(name, defaultValue);
    }

    public double getDoubleExtra(String name, double defaultValue) {
        return mExtras == null ? defaultValue : mExtras.getDouble(name, defaultValue);
    }

    public String getStringExtra(String name) {
        return mExtras == null ? null : mExtras.getString(name);
    }

    public CharSequence getCharSequenceExtra(String name) {
        return mExtras == null ? null : mExtras.getCharSequence(name);
    }

    public <T extends Parcelable> T getParcelableExtra(String name) {
        return mExtras == null ? null : mExtras.<T>getParcelable(name);
    }

    public <T> T getParcelableExtra(String name, Class<T> clazz) {
        return mExtras == null ? null : mExtras.getParcelable(name, clazz);
    }

    public Parcelable[] getParcelableArrayExtra(String name) {
        return mExtras == null ? null : mExtras.getParcelableArray(name);
    }

    public <T extends Parcelable> ArrayList<T> getParcelableArrayListExtra(String name) {
        return mExtras == null ? null : mExtras.<T>getParcelableArrayList(name);
    }

    public <T> T[] getParcelableArrayExtra(String name, Class<T> clazz) {
        return mExtras == null ? null : mExtras.getParcelableArray(name, clazz);
    }

    public <T> ArrayList<T> getParcelableArrayListExtra(String name, Class<? extends T> clazz) {
        return mExtras == null ? null : mExtras.<T>getParcelableArrayList(name, clazz);
    }

    public Serializable getSerializableExtra(String name) {
        return mExtras == null ? null : mExtras.getSerializable(name);
    }

    public <T extends Serializable> T getSerializableExtra(String name, Class<T> clazz) {
        return mExtras == null ? null : mExtras.getSerializable(name, clazz);
    }

    public ArrayList<Integer> getIntegerArrayListExtra(String name) {
        return mExtras == null ? null : mExtras.getIntegerArrayList(name);
    }

    public ArrayList<String> getStringArrayListExtra(String name) {
        return mExtras == null ? null : mExtras.getStringArrayList(name);
    }

    public ArrayList<CharSequence> getCharSequenceArrayListExtra(String name) {
        return mExtras == null ? null : mExtras.getCharSequenceArrayList(name);
    }

    public boolean[] getBooleanArrayExtra(String name) {
        return mExtras == null ? null : mExtras.getBooleanArray(name);
    }

    public byte[] getByteArrayExtra(String name) {
        return mExtras == null ? null : mExtras.getByteArray(name);
    }

    public short[] getShortArrayExtra(String name) {
        return mExtras == null ? null : mExtras.getShortArray(name);
    }

    public char[] getCharArrayExtra(String name) {
        return mExtras == null ? null : mExtras.getCharArray(name);
    }

    public int[] getIntArrayExtra(String name) {
        return mExtras == null ? null : mExtras.getIntArray(name);
    }

    public long[] getLongArrayExtra(String name) {
        return mExtras == null ? null : mExtras.getLongArray(name);
    }

    public float[] getFloatArrayExtra(String name) {
        return mExtras == null ? null : mExtras.getFloatArray(name);
    }

    public double[] getDoubleArrayExtra(String name) {
        return mExtras == null ? null : mExtras.getDoubleArray(name);
    }

    public String[] getStringArrayExtra(String name) {
        return mExtras == null ? null : mExtras.getStringArray(name);
    }

    public CharSequence[] getCharSequenceArrayExtra(String name) {
        return mExtras == null ? null : mExtras.getCharSequenceArray(name);
    }

    public Bundle getBundleExtra(String name) {
        return mExtras == null ? null : mExtras.getBundle(name);
    }

    // --- comparison ---------------------------------------------------------------------

    public boolean filterEquals(Intent other) {
        if (other == null) return false;
        return Objects.equals(mAction, other.mAction) && Objects.equals(mData, other.mData)
                && Objects.equals(mType, other.mType) && Objects.equals(mIdentifier, other.mIdentifier)
                && Objects.equals(mPackage, other.mPackage) && Objects.equals(mComponent, other.mComponent)
                && Objects.equals(mCategories, other.mCategories);
    }

    public int filterHashCode() {
        int code = 0;
        if (mAction != null) code += mAction.hashCode();
        if (mData != null) code += mData.hashCode();
        if (mType != null) code += mType.hashCode();
        if (mIdentifier != null) code += mIdentifier.hashCode();
        if (mPackage != null) code += mPackage.hashCode();
        if (mComponent != null) code += mComponent.hashCode();
        if (mCategories != null) code += mCategories.hashCode();
        return code;
    }

    public int fillIn(Intent other, int flags) {
        int changes = 0;
        if (other.mAction != null && (mAction == null || (flags & FILL_IN_ACTION) != 0)) {
            mAction = other.mAction;
            changes |= FILL_IN_ACTION;
        }
        if ((other.mData != null || other.mType != null)
                && ((mData == null && mType == null) || (flags & FILL_IN_DATA) != 0)) {
            mData = other.mData;
            mType = other.mType;
            changes |= FILL_IN_DATA;
        }
        if (other.mCategories != null && (mCategories == null || (flags & FILL_IN_CATEGORIES) != 0)) {
            mCategories = new HashSet<String>(other.mCategories);
            changes |= FILL_IN_CATEGORIES;
        }
        if (other.mIdentifier != null && (mIdentifier == null || (flags & FILL_IN_IDENTIFIER) != 0)) {
            mIdentifier = other.mIdentifier;
            changes |= FILL_IN_IDENTIFIER;
        }
        if (other.mPackage != null && (mPackage == null || (flags & FILL_IN_PACKAGE) != 0) && mSelector == null) {
            mPackage = other.mPackage;
            changes |= FILL_IN_PACKAGE;
        }
        if (other.mSelector != null && (flags & FILL_IN_SELECTOR) != 0 && mPackage == null) {
            mSelector = new Intent(other.mSelector);
            changes |= FILL_IN_SELECTOR;
        }
        if (other.mClipData != null && (mClipData == null || (flags & FILL_IN_CLIP_DATA) != 0)) {
            mClipData = other.mClipData;
            changes |= FILL_IN_CLIP_DATA;
        }
        if (other.mSourceBounds != null && (mSourceBounds == null || (flags & FILL_IN_SOURCE_BOUNDS) != 0)) {
            mSourceBounds = new Rect(other.mSourceBounds);
            changes |= FILL_IN_SOURCE_BOUNDS;
        }
        if (other.mComponent != null && (flags & FILL_IN_COMPONENT) != 0) {
            mComponent = other.mComponent;
            changes |= FILL_IN_COMPONENT;
        }
        mFlags |= other.mFlags;
        if (other.mExtras != null) {
            Bundle merged = new Bundle(other.mExtras);
            if (mExtras != null) merged.putAll(mExtras);
            mExtras = merged;
        }
        return changes;
    }

    // --- parceling ---------------------------------------------------------------------

    public static final Parcelable.Creator<Intent> CREATOR = new Parcelable.Creator<Intent>() {
        public Intent createFromParcel(Parcel in) {
            Intent i = new Intent();
            i.readFromParcel(in);
            return i;
        }

        public Intent[] newArray(int size) {
            return new Intent[size];
        }
    };

    @Override
    public int describeContents() {
        return 0;
    }

    @Override
    public void writeToParcel(Parcel out, int flags) {
        out.writeString(mAction);
        Uri.writeToParcel(out, mData);
        out.writeString(mType);
        out.writeString(mIdentifier);
        out.writeInt(mFlags);
        out.writeString(mPackage);
        out.writeString(mComponent != null ? mComponent.flattenToString() : null);
        if (mCategories != null) {
            out.writeInt(mCategories.size());
            for (String c : mCategories) out.writeString(c);
        } else {
            out.writeInt(0);
        }
        out.writeBundle(mExtras);
        out.writeTypedObject(mSelector, flags);
        out.writeTypedObject(mSourceBounds, flags);
        out.writeTypedObject(mClipData, flags);
    }

    public void readFromParcel(Parcel in) {
        setAction(in.readString());
        mData = Uri.CREATOR.createFromParcel(in);
        mType = in.readString();
        mIdentifier = in.readString();
        mFlags = in.readInt();
        mPackage = in.readString();
        String component = in.readString();
        mComponent = component != null ? ComponentName.unflattenFromString(component) : null;
        int n = in.readInt();
        mCategories = null;
        for (int i = 0; i < n; i++) addCategory(in.readString());
        mExtras = in.readBundle();
        mSelector = in.readTypedObject(CREATOR);
        mSourceBounds = in.readTypedObject(Rect.CREATOR);
        mClipData = in.readTypedObject(ClipData.CREATOR);
    }

    /** A copy made by flattening, as the system makes when an intent crosses processes. */
    public Intent copyThroughParcel(ClassLoader loader) {
        Parcel p = Parcel.obtain();
        writeToParcel(p, 0);
        p.setDataPosition(0);
        Intent copy = new Intent();
        copy.readFromParcel(p);
        if (copy.mExtras != null) copy.mExtras.setClassLoader(loader);
        p.recycle();
        return copy;
    }

    // --- URI form ------------------------------------------------------------------------

    /**
     * flags: with URI_INTENT_SCHEME "intent:", with URI_ANDROID_APP_SCHEME "android-app://package/scheme/host/path"; else the data
     * comes first. The rest of the intent follows as "#Intent;name=value;...;end". Extras that are not simple values are left out.
     */
    public String toUri(int flags) {
        final StringBuilder uri = new StringBuilder(128);
        String scheme = null, usual = ACTION_VIEW, known = null;
        if ((flags & URI_ANDROID_APP_SCHEME) != 0) {
            if (mPackage == null) throw new IllegalArgumentException("Intent must include an explicit package name to build an android-app: " + this);
            uri.append("android-app://").append(Uri.encode(mPackage));
            known = mPackage;
            if (mData == null || mData.getScheme() == null) {
                usual = ACTION_MAIN;
            } else {
                uri.append('/').append(mData.getScheme());
                if (mData.getEncodedAuthority() != null) {
                    uri.append('/').append(mData.getEncodedAuthority());
                    if (mData.getEncodedPath() != null) uri.append(mData.getEncodedPath());
                    if (mData.getEncodedQuery() != null) uri.append('?').append(mData.getEncodedQuery());
                    if (mData.getEncodedFragment() != null) uri.append('#').append(mData.getEncodedFragment());
                }
            }
        } else {
            String data = mData != null ? mData.toString() : "";
            if ((flags & URI_INTENT_SCHEME) != 0) {
                if (mData == null) {
                    uri.append("intent:");
                } else if (data.matches("(?s)[a-zA-Z0-9.+-]+:.*")) {
                    scheme = data.substring(0, data.indexOf(':'));
                    uri.append("intent:");
                    data = data.substring(scheme.length() + 1);
                }
            }
            uri.append(data);
        }
        final int start = uri.length();
        appendFields(uri, scheme, usual, known);
        if (mSelector != null) {
            uri.append("SEL;");
            mSelector.appendFields(uri, mSelector.mData != null ? mSelector.mData.getScheme() : null, null, null);
        }
        if (uri.length() > start) uri.insert(start, "#Intent;").append("end");
        return uri.toString();
    }

    private void appendFields(StringBuilder uri, String scheme, String usualAction, String knownPackage) {
        append(uri, "scheme", Uri.encode(scheme));
        if (mAction != null && !mAction.equals(usualAction)) append(uri, "action", Uri.encode(mAction));
        if (mCategories != null) {
            for (String c : mCategories) append(uri, "category", Uri.encode(c));
        }
        append(uri, "type", Uri.encode(mType, "/"));
        append(uri, "identifier", Uri.encode(mIdentifier, "/"));
        if (mFlags != 0) append(uri, "launchFlags", "0x" + Integer.toHexString(mFlags));
        if (mPackage != null && !mPackage.equals(knownPackage)) append(uri, "package", Uri.encode(mPackage));
        if (mComponent != null) append(uri, "component", Uri.encode(mComponent.flattenToShortString(), "/"));
        if (mSourceBounds != null) append(uri, "sourceBounds", Uri.encode(mSourceBounds.flattenToString()));
        if (mExtras == null) return;
        for (String key : mExtras.keySet()) {
            final Object value = mExtras.get(key);
            final String type = value instanceof String ? "S" : value instanceof Boolean ? "B" : value instanceof Byte ? "b"
                    : value instanceof Character ? "c" : value instanceof Double ? "d" : value instanceof Float ? "f"
                    : value instanceof Integer ? "i" : value instanceof Long ? "l" : value instanceof Short ? "s" : null;
            if (type != null) append(uri, type + "." + Uri.encode(key), Uri.encode(value.toString()));
        }
    }

    private static void append(StringBuilder uri, String name, String value) {
        if (value != null) uri.append(name).append('=').append(value).append(';');
    }

    @Deprecated
    public String toURI() {
        return toUri(0);
    }

    /** What toUri makes, also when it comes from a web page: rights to read data are taken out unless flags has URI_ALLOW_UNSAFE. */
    public static Intent parseUri(String uri, int flags) throws java.net.URISyntaxException {
        final boolean app = uri.startsWith("android-app:");
        int at = uri.lastIndexOf('#');
        if (at >= 0 && !uri.startsWith("#Intent;", at)) at = -1;
        if (!app && (at < 0 || (flags & (URI_INTENT_SCHEME | URI_ANDROID_APP_SCHEME)) != 0 && !uri.startsWith("intent:"))) {
            return new Intent(ACTION_VIEW, Uri.parse(uri));
        }
        final Intent result = new Intent(ACTION_VIEW);
        Intent intent = result;
        boolean action = false;
        String scheme = null;
        int i = at < 0 ? uri.length() : at + "#Intent;".length();
        try {
            for (int end; at >= 0 && !uri.startsWith("end", i); i = end + 1) {
                end = uri.indexOf(';', i);
                if (end < 0) throw new java.net.URISyntaxException(uri, "uri end not found");
                final String field = uri.substring(i, end);
                final int equal = field.indexOf('=');
                final String name = equal < 0 ? field : field.substring(0, equal), value = equal < 0 ? "" : Uri.decode(field.substring(equal + 1));
                if (field.equals("SEL")) {
                    intent = new Intent();
                } else if (name.equals("action")) {
                    intent.setAction(value);
                    action |= intent == result;
                } else if (name.equals("scheme")) {
                    if (intent == result) scheme = value;
                    else intent.mData = Uri.parse(value + ":");
                } else if (!intent.setField(name, value, flags)) {
                    throw new java.net.URISyntaxException(uri, "unknown EXTRA type", i);
                }
            }
            if (intent != result && result.mPackage == null) result.mSelector = intent;
            String data = at < 0 ? uri : uri.substring(0, at);
            if (data.startsWith("intent:")) {
                data = (scheme != null ? scheme + ":" : "") + data.substring("intent:".length());
            } else if (app) {
                // //package/scheme/host/path
                final String[] parts = data.startsWith("//", 12) ? data.substring(14).split("/", 4) : new String[] {null};
                if (parts[0] != null) result.mPackage = Uri.decode(parts[0]);
                if (parts.length > 1 && !parts[1].isEmpty()) scheme = Uri.decode(parts[1]);
                if (parts[0] != null && scheme == null && !action) result.setAction(ACTION_MAIN);
                data = scheme == null || parts[0] == null ? "" : parts.length < 3 ? scheme + ":"
                        : scheme + "://" + parts[2] + (parts.length > 3 ? "/" + parts[3] : "");
            }
            if (!data.isEmpty()) result.mData = Uri.parse(data);
            return result;
        } catch (IndexOutOfBoundsException e) {
            throw new java.net.URISyntaxException(uri, "illegal Intent URI format", i);
        }
    }

    /** False when there is no field of that name. A letter and a point in front stand for an extra and its type. */
    private boolean setField(String name, String value, int uriFlags) {
        switch (name) {
            case "category":
                addCategory(value);
                return true;
            case "type":
                mType = value;
                return true;
            case "identifier":
                mIdentifier = value;
                return true;
            case "launchFlags":
                mFlags = Long.decode(value).intValue();
                if ((uriFlags & URI_ALLOW_UNSAFE) == 0) mFlags &= ~GRANTS;
                return true;
            case "extendedLaunchFlags":
                return true;
            case "package":
                mPackage = value;
                return true;
            case "component":
                mComponent = ComponentName.unflattenFromString(value);
                return true;
            case "sourceBounds":
                mSourceBounds = Rect.unflattenFromString(value);
                return true;
        }
        final String key = Uri.decode(name.substring(2));
        switch (name.charAt(1) == '.' ? name.charAt(0) : ' ') {
            case 'S':
                putExtra(key, value);
                return true;
            case 'B':
                putExtra(key, Boolean.parseBoolean(value));
                return true;
            case 'b':
                putExtra(key, Byte.parseByte(value));
                return true;
            case 'c':
                putExtra(key, value.charAt(0));
                return true;
            case 'd':
                putExtra(key, Double.parseDouble(value));
                return true;
            case 'f':
                putExtra(key, Float.parseFloat(value));
                return true;
            case 'i':
                putExtra(key, Integer.parseInt(value));
                return true;
            case 'l':
                putExtra(key, Long.parseLong(value));
                return true;
            case 's':
                putExtra(key, Short.parseShort(value));
                return true;
            default:
                return false;
        }
    }

    public static Intent getIntent(String uri) throws java.net.URISyntaxException {
        return parseUri(uri, 0);
    }

    @Override
    public String toString() {
        StringBuilder b = new StringBuilder("Intent { ");
        if (mAction != null) b.append("act=").append(mAction).append(' ');
        if (mCategories != null) b.append("cat=").append(mCategories).append(' ');
        if (mData != null) b.append("dat=").append(mData.getScheme()).append(":... ");
        if (mType != null) b.append("typ=").append(mType).append(' ');
        if (mFlags != 0) b.append("flg=0x").append(Integer.toHexString(mFlags)).append(' ');
        if (mPackage != null) b.append("pkg=").append(mPackage).append(' ');
        if (mComponent != null) b.append("cmp=").append(mComponent.flattenToShortString()).append(' ');
        if (mSourceBounds != null) b.append("bnds=").append(mSourceBounds.toShortString()).append(' ');
        if (mClipData != null) b.append("(has clip) ");
        if (mExtras != null) b.append("(has extras) ");
        if (mSelector != null) b.append("sel=").append(mSelector).append(' ');
        return b.append('}').toString();
    }
}
