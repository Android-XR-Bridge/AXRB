package android.app;

import android.content.Context;
import android.graphics.Bitmap;
import android.graphics.drawable.Icon;
import android.media.AudioAttributes;
import android.net.Uri;
import android.os.Bundle;
import java.util.ArrayList;
import java.util.Arrays;

/** Notifications are never shown in this runtime (NotificationManager logs them). */
public class Notification {
    public static final int FLAG_SHOW_LIGHTS = 0x1;
    public static final int FLAG_ONGOING_EVENT = 0x2;
    public static final int FLAG_INSISTENT = 0x4;
    public static final int FLAG_ONLY_ALERT_ONCE = 0x8;
    public static final int FLAG_AUTO_CANCEL = 0x10;
    public static final int FLAG_NO_CLEAR = 0x20;
    public static final int FLAG_FOREGROUND_SERVICE = 0x40;
    @Deprecated
    public static final int FLAG_HIGH_PRIORITY = 0x80;
    public static final int FLAG_LOCAL_ONLY = 0x100;
    public static final int FLAG_GROUP_SUMMARY = 0x200;
    public static final int FLAG_BUBBLE = 0x1000;

    public static final int PRIORITY_DEFAULT = 0;
    public static final int PRIORITY_LOW = -1;
    public static final int PRIORITY_MIN = -2;
    public static final int PRIORITY_HIGH = 1;
    public static final int PRIORITY_MAX = 2;

    public static final int DEFAULT_ALL = ~0;
    public static final int DEFAULT_SOUND = 1;
    public static final int DEFAULT_VIBRATE = 2;
    public static final int DEFAULT_LIGHTS = 4;

    public static final int STREAM_DEFAULT = -1;
    public static final AudioAttributes AUDIO_ATTRIBUTES_DEFAULT = new AudioAttributes.Builder()
            .setContentType(AudioAttributes.CONTENT_TYPE_SONIFICATION)
            .setUsage(AudioAttributes.USAGE_NOTIFICATION)
            .build();

    public static final int VISIBILITY_PUBLIC = 1;
    public static final int VISIBILITY_PRIVATE = 0;
    public static final int VISIBILITY_SECRET = -1;
    public static final int COLOR_DEFAULT = 0;

    public static final int BADGE_ICON_NONE = 0;
    public static final int BADGE_ICON_SMALL = 1;
    public static final int BADGE_ICON_LARGE = 2;

    public static final int GROUP_ALERT_ALL = 0;
    public static final int GROUP_ALERT_SUMMARY = 1;
    public static final int GROUP_ALERT_CHILDREN = 2;

    public static final int FOREGROUND_SERVICE_DEFAULT = 0;
    public static final int FOREGROUND_SERVICE_IMMEDIATE = 1;
    public static final int FOREGROUND_SERVICE_DEFERRED = 2;

    public static final String CATEGORY_CALL = "call";
    public static final String CATEGORY_NAVIGATION = "navigation";
    public static final String CATEGORY_MESSAGE = "msg";
    public static final String CATEGORY_EMAIL = "email";
    public static final String CATEGORY_EVENT = "event";
    public static final String CATEGORY_PROMO = "promo";
    public static final String CATEGORY_ALARM = "alarm";
    public static final String CATEGORY_PROGRESS = "progress";
    public static final String CATEGORY_SOCIAL = "social";
    public static final String CATEGORY_ERROR = "err";
    public static final String CATEGORY_TRANSPORT = "transport";
    public static final String CATEGORY_SYSTEM = "sys";
    public static final String CATEGORY_SERVICE = "service";
    public static final String CATEGORY_REMINDER = "reminder";
    public static final String CATEGORY_RECOMMENDATION = "recommendation";
    public static final String CATEGORY_STATUS = "status";
    public static final String CATEGORY_WORKOUT = "workout";
    public static final String CATEGORY_LOCATION_SHARING = "location_sharing";
    public static final String CATEGORY_STOPWATCH = "stopwatch";
    public static final String CATEGORY_MISSED_CALL = "missed_call";

    public static final String EXTRA_TITLE = "android.title";
    public static final String EXTRA_TITLE_BIG = "android.title.big";
    public static final String EXTRA_TEXT = "android.text";
    public static final String EXTRA_SUB_TEXT = "android.subText";
    public static final String EXTRA_INFO_TEXT = "android.infoText";
    public static final String EXTRA_SUMMARY_TEXT = "android.summaryText";
    public static final String EXTRA_BIG_TEXT = "android.bigText";
    public static final String EXTRA_PROGRESS = "android.progress";
    public static final String EXTRA_PROGRESS_MAX = "android.progressMax";
    public static final String EXTRA_PROGRESS_INDETERMINATE = "android.progressIndeterminate";
    public static final String EXTRA_SHOW_CHRONOMETER = "android.showChronometer";
    public static final String EXTRA_CHRONOMETER_COUNT_DOWN = "android.chronometerCountDown";
    public static final String EXTRA_SHOW_WHEN = "android.showWhen";
    public static final String EXTRA_COLORIZED = "android.colorized";
    public static final String EXTRA_REMOTE_INPUT_HISTORY = "android.remoteInputHistory";
    public static final String EXTRA_PEOPLE = "android.people";
    public static final String EXTRA_TEMPLATE = "android.template";
    public static final String EXTRA_CHANNEL_ID = "android.intent.extra.CHANNEL_ID";
    public static final String EXTRA_NOTIFICATION_ID = "android.intent.extra.NOTIFICATION_ID";
    public static final String EXTRA_NOTIFICATION_TAG = "android.intent.extra.NOTIFICATION_TAG";

    public int flags;
    public int defaults;
    public int icon;
    public int iconLevel;
    public int number;
    public long when;
    public CharSequence tickerText;
    public PendingIntent contentIntent;
    public PendingIntent deleteIntent;
    public PendingIntent fullScreenIntent;
    @Deprecated
    public Bitmap largeIcon;
    @Deprecated
    public Uri sound;
    @Deprecated
    public int audioStreamType = STREAM_DEFAULT;
    @Deprecated
    public AudioAttributes audioAttributes = AUDIO_ATTRIBUTES_DEFAULT;
    @Deprecated
    public long[] vibrate;
    @Deprecated
    public int ledARGB;
    @Deprecated
    public int ledOnMS;
    @Deprecated
    public int ledOffMS;
    @Deprecated
    public int priority;
    public int color = COLOR_DEFAULT;
    public int visibility;
    public String category;
    public Notification publicVersion;
    public Action[] actions;
    public Bundle extras = new Bundle();

    private String mChannelId;
    private String mGroupKey;
    private String mSortKey;
    private String mShortcutId;
    private CharSequence mSettingsText;
    private long mTimeout;
    private int mBadgeIcon = BADGE_ICON_NONE;
    private int mGroupAlertBehavior = GROUP_ALERT_ALL;
    private boolean mAllowSystemGeneratedContextualActions = true;
    private Icon mSmallIcon;
    private Icon mLargeIcon;

    public Notification() {}

    @Deprecated
    public Notification(int icon, CharSequence tickerText, long when) {
        this.icon = icon;
        this.tickerText = tickerText;
        this.when = when;
    }

    public String getChannelId() {
        return mChannelId;
    }

    public String getGroup() {
        return mGroupKey;
    }

    public String getSortKey() {
        return mSortKey;
    }

    public String getShortcutId() {
        return mShortcutId;
    }

    public CharSequence getSettingsText() {
        return mSettingsText;
    }

    public long getTimeoutAfter() {
        return mTimeout;
    }

    public int getBadgeIconType() {
        return mBadgeIcon;
    }

    public int getGroupAlertBehavior() {
        return mGroupAlertBehavior;
    }

    public boolean getAllowSystemGeneratedContextualActions() {
        return mAllowSystemGeneratedContextualActions;
    }

    public Icon getSmallIcon() {
        return mSmallIcon;
    }

    public Icon getLargeIcon() {
        return mLargeIcon;
    }

    @Override
    public Notification clone() {
        Notification n = new Notification();
        n.flags = flags;
        n.defaults = defaults;
        n.icon = icon;
        n.iconLevel = iconLevel;
        n.number = number;
        n.when = when;
        n.tickerText = tickerText;
        n.contentIntent = contentIntent;
        n.deleteIntent = deleteIntent;
        n.fullScreenIntent = fullScreenIntent;
        n.largeIcon = largeIcon;
        n.sound = sound;
        n.audioStreamType = audioStreamType;
        n.audioAttributes = audioAttributes;
        n.vibrate = vibrate != null ? vibrate.clone() : null;
        n.ledARGB = ledARGB;
        n.ledOnMS = ledOnMS;
        n.ledOffMS = ledOffMS;
        n.priority = priority;
        n.color = color;
        n.visibility = visibility;
        n.category = category;
        n.publicVersion = publicVersion != null ? publicVersion.clone() : null;
        n.actions = actions != null ? actions.clone() : null;
        n.extras = new Bundle(extras);
        n.mChannelId = mChannelId;
        n.mGroupKey = mGroupKey;
        n.mSortKey = mSortKey;
        n.mShortcutId = mShortcutId;
        n.mSettingsText = mSettingsText;
        n.mTimeout = mTimeout;
        n.mBadgeIcon = mBadgeIcon;
        n.mGroupAlertBehavior = mGroupAlertBehavior;
        n.mAllowSystemGeneratedContextualActions = mAllowSystemGeneratedContextualActions;
        n.mSmallIcon = mSmallIcon;
        n.mLargeIcon = mLargeIcon;
        return n;
    }

    @Override
    public String toString() {
        return "Notification(channel=" + mChannelId + " title=" + extras.getCharSequence(EXTRA_TITLE)
                + " text=" + extras.getCharSequence(EXTRA_TEXT) + " flags=0x" + Integer.toHexString(flags) + ")";
    }

    public static class Action {
        public static final int SEMANTIC_ACTION_NONE = 0;
        public static final int SEMANTIC_ACTION_REPLY = 1;
        public static final int SEMANTIC_ACTION_MARK_AS_READ = 2;
        public static final int SEMANTIC_ACTION_MARK_AS_UNREAD = 3;
        public static final int SEMANTIC_ACTION_DELETE = 4;
        public static final int SEMANTIC_ACTION_ARCHIVE = 5;
        public static final int SEMANTIC_ACTION_MUTE = 6;
        public static final int SEMANTIC_ACTION_UNMUTE = 7;
        public static final int SEMANTIC_ACTION_THUMBS_UP = 8;
        public static final int SEMANTIC_ACTION_THUMBS_DOWN = 9;
        public static final int SEMANTIC_ACTION_CALL = 10;

        @Deprecated
        public int icon;
        public CharSequence title;
        public PendingIntent actionIntent;

        private Icon mIcon;
        private Bundle mExtras;
        private RemoteInput[] mRemoteInputs;
        private boolean mAllowGeneratedReplies = true;
        private int mSemanticAction;
        private boolean mContextual;
        private boolean mAuthenticationRequired;

        @Deprecated
        public Action(int icon, CharSequence title, PendingIntent intent) {
            this(icon != 0 ? Icon.createWithResource("", icon) : null, title, intent, new Bundle(), null, true,
                    SEMANTIC_ACTION_NONE, false, false);
            this.icon = icon;
        }

        private Action(Icon icon, CharSequence title, PendingIntent intent, Bundle extras, RemoteInput[] remoteInputs,
                boolean allowGeneratedReplies, int semanticAction, boolean contextual, boolean authRequired) {
            mIcon = icon;
            if (icon != null && icon.getType() == Icon.TYPE_RESOURCE) this.icon = icon.getResId();
            this.title = title;
            this.actionIntent = intent;
            mExtras = extras != null ? extras : new Bundle();
            mRemoteInputs = remoteInputs;
            mAllowGeneratedReplies = allowGeneratedReplies;
            mSemanticAction = semanticAction;
            mContextual = contextual;
            mAuthenticationRequired = authRequired;
        }

        public Icon getIcon() {
            if (mIcon == null && icon != 0) mIcon = Icon.createWithResource("", icon);
            return mIcon;
        }

        public Bundle getExtras() {
            return mExtras;
        }

        public RemoteInput[] getRemoteInputs() {
            return mRemoteInputs;
        }

        public RemoteInput[] getDataOnlyRemoteInputs() {
            if (mRemoteInputs == null) return null;
            ArrayList<RemoteInput> out = new ArrayList<RemoteInput>();
            for (RemoteInput r : mRemoteInputs) if (r.isDataOnly()) out.add(r);
            return out.isEmpty() ? null : out.toArray(new RemoteInput[0]);
        }

        public boolean getAllowGeneratedReplies() {
            return mAllowGeneratedReplies;
        }

        public int getSemanticAction() {
            return mSemanticAction;
        }

        public boolean isContextual() {
            return mContextual;
        }

        public boolean isAuthenticationRequired() {
            return mAuthenticationRequired;
        }

        @Override
        public Action clone() {
            return new Action(getIcon(), title, actionIntent, new Bundle(mExtras),
                    mRemoteInputs != null ? mRemoteInputs.clone() : null, mAllowGeneratedReplies, mSemanticAction,
                    mContextual, mAuthenticationRequired);
        }

        public static final class Builder {
            private final Icon mIcon;
            private final CharSequence mTitle;
            private final PendingIntent mIntent;
            private final Bundle mExtras;
            private final ArrayList<RemoteInput> mRemoteInputs = new ArrayList<RemoteInput>();
            private boolean mAllowGeneratedReplies = true;
            private int mSemanticAction;
            private boolean mContextual;
            private boolean mAuthenticationRequired;

            @Deprecated
            public Builder(int icon, CharSequence title, PendingIntent intent) {
                this(icon != 0 ? Icon.createWithResource("", icon) : null, title, intent);
            }

            public Builder(Icon icon, CharSequence title, PendingIntent intent) {
                mIcon = icon;
                mTitle = title;
                mIntent = intent;
                mExtras = new Bundle();
            }

            public Builder(Action action) {
                mIcon = action.getIcon();
                mTitle = action.title;
                mIntent = action.actionIntent;
                mExtras = new Bundle(action.mExtras);
                if (action.mRemoteInputs != null) mRemoteInputs.addAll(Arrays.asList(action.mRemoteInputs));
                mAllowGeneratedReplies = action.mAllowGeneratedReplies;
                mSemanticAction = action.mSemanticAction;
                mContextual = action.mContextual;
                mAuthenticationRequired = action.mAuthenticationRequired;
            }

            public Builder addExtras(Bundle extras) {
                if (extras != null) mExtras.putAll(extras);
                return this;
            }

            public Bundle getExtras() {
                return mExtras;
            }

            public Builder addRemoteInput(RemoteInput remoteInput) {
                mRemoteInputs.add(remoteInput);
                return this;
            }

            public Builder setAllowGeneratedReplies(boolean allowGeneratedReplies) {
                mAllowGeneratedReplies = allowGeneratedReplies;
                return this;
            }

            public Builder setSemanticAction(int semanticAction) {
                mSemanticAction = semanticAction;
                return this;
            }

            public Builder setContextual(boolean isContextual) {
                mContextual = isContextual;
                return this;
            }

            public Builder setAuthenticationRequired(boolean authenticationRequired) {
                mAuthenticationRequired = authenticationRequired;
                return this;
            }

            public Action build() {
                if (mContextual && mIntent == null) {
                    throw new NullPointerException("Contextual Actions must contain a valid PendingIntent");
                }
                RemoteInput[] inputs = mRemoteInputs.isEmpty() ? null : mRemoteInputs.toArray(new RemoteInput[0]);
                return new Action(mIcon, mTitle, mIntent, mExtras, inputs, mAllowGeneratedReplies, mSemanticAction,
                        mContextual, mAuthenticationRequired);
            }
        }
    }

    /** Base of the expanded-layout styles; only their extras are recorded. */
    public abstract static class Style {
        protected Builder mBuilder;
        CharSequence mBigContentTitle;
        CharSequence mSummaryText;

        public Style() {}

        public void setBuilder(Builder builder) {
            if (mBuilder != builder) {
                mBuilder = builder;
                if (builder != null) builder.setStyle(this);
            }
        }

        protected void internalSetBigContentTitle(CharSequence title) {
            mBigContentTitle = title;
        }

        protected void internalSetSummaryText(CharSequence cs) {
            mSummaryText = cs;
        }

        void addExtras(Bundle extras) {
            if (mBigContentTitle != null) extras.putCharSequence(EXTRA_TITLE_BIG, mBigContentTitle);
            if (mSummaryText != null) extras.putCharSequence(EXTRA_SUMMARY_TEXT, mSummaryText);
            extras.putString(EXTRA_TEMPLATE, getClass().getName());
        }

        public Notification build() {
            if (mBuilder == null) throw new IllegalArgumentException("Style requires a valid Builder object");
            return mBuilder.build();
        }
    }

    public static class BigTextStyle extends Style {
        private CharSequence mBigText;

        public BigTextStyle() {}

        @Deprecated
        public BigTextStyle(Builder builder) {
            setBuilder(builder);
        }

        public BigTextStyle setBigContentTitle(CharSequence title) {
            internalSetBigContentTitle(title);
            return this;
        }

        public BigTextStyle setSummaryText(CharSequence cs) {
            internalSetSummaryText(cs);
            return this;
        }

        public BigTextStyle bigText(CharSequence cs) {
            mBigText = cs;
            return this;
        }

        @Override
        void addExtras(Bundle extras) {
            super.addExtras(extras);
            if (mBigText != null) extras.putCharSequence(EXTRA_BIG_TEXT, mBigText);
        }
    }

    public static class Builder {
        private final Context mContext;
        private final Notification mN;
        private final Bundle mUserExtras = new Bundle();
        private final ArrayList<Action> mActions = new ArrayList<Action>();
        private final ArrayList<String> mPeople = new ArrayList<String>();
        private Style mStyle;

        public Builder(Context context, String channelId) {
            mContext = context;
            mN = new Notification();
            mN.when = System.currentTimeMillis();
            mN.mChannelId = channelId;
            mN.priority = PRIORITY_DEFAULT;
        }

        @Deprecated
        public Builder(Context context) {
            this(context, (String) null);
        }

        public Builder setWhen(long when) {
            mN.when = when;
            return this;
        }

        public Builder setShowWhen(boolean show) {
            mN.extras.putBoolean(EXTRA_SHOW_WHEN, show);
            return this;
        }

        public Builder setUsesChronometer(boolean b) {
            mN.extras.putBoolean(EXTRA_SHOW_CHRONOMETER, b);
            return this;
        }

        public Builder setChronometerCountDown(boolean countDown) {
            mN.extras.putBoolean(EXTRA_CHRONOMETER_COUNT_DOWN, countDown);
            return this;
        }

        public Builder setSmallIcon(int icon) {
            return setSmallIcon(icon != 0 ? Icon.createWithResource(mContext, icon) : null);
        }

        public Builder setSmallIcon(int icon, int level) {
            mN.iconLevel = level;
            return setSmallIcon(icon);
        }

        public Builder setSmallIcon(Icon icon) {
            mN.mSmallIcon = icon;
            mN.icon = icon != null && icon.getType() == Icon.TYPE_RESOURCE ? icon.getResId() : 0;
            return this;
        }

        public Builder setContentTitle(CharSequence title) {
            mN.extras.putCharSequence(EXTRA_TITLE, title);
            return this;
        }

        public Builder setContentText(CharSequence text) {
            mN.extras.putCharSequence(EXTRA_TEXT, text);
            return this;
        }

        public Builder setSubText(CharSequence text) {
            mN.extras.putCharSequence(EXTRA_SUB_TEXT, text);
            return this;
        }

        public Builder setSettingsText(CharSequence text) {
            mN.mSettingsText = text;
            return this;
        }

        public Builder setRemoteInputHistory(CharSequence[] text) {
            mN.extras.putCharSequenceArray(EXTRA_REMOTE_INPUT_HISTORY, text);
            return this;
        }

        public Builder setNumber(int number) {
            mN.number = number;
            return this;
        }

        @Deprecated
        public Builder setContentInfo(CharSequence info) {
            mN.extras.putCharSequence(EXTRA_INFO_TEXT, info);
            return this;
        }

        public Builder setProgress(int max, int progress, boolean indeterminate) {
            mN.extras.putInt(EXTRA_PROGRESS, progress);
            mN.extras.putInt(EXTRA_PROGRESS_MAX, max);
            mN.extras.putBoolean(EXTRA_PROGRESS_INDETERMINATE, indeterminate);
            return this;
        }

        public Builder setContentIntent(PendingIntent intent) {
            mN.contentIntent = intent;
            return this;
        }

        public Builder setDeleteIntent(PendingIntent intent) {
            mN.deleteIntent = intent;
            return this;
        }

        public Builder setFullScreenIntent(PendingIntent intent, boolean highPriority) {
            mN.fullScreenIntent = intent;
            setFlag(FLAG_HIGH_PRIORITY, highPriority);
            return this;
        }

        public Builder setTicker(CharSequence tickerText) {
            mN.tickerText = tickerText;
            return this;
        }

        public Builder setLargeIcon(Bitmap b) {
            return setLargeIcon(b != null ? Icon.createWithBitmap(b) : null);
        }

        public Builder setLargeIcon(Icon icon) {
            mN.mLargeIcon = icon;
            return this;
        }

        @Deprecated
        public Builder setSound(Uri sound) {
            mN.sound = sound;
            mN.audioAttributes = AUDIO_ATTRIBUTES_DEFAULT;
            return this;
        }

        @Deprecated
        public Builder setSound(Uri sound, int streamType) {
            mN.sound = sound;
            mN.audioStreamType = streamType;
            return this;
        }

        @Deprecated
        public Builder setSound(Uri sound, AudioAttributes audioAttributes) {
            mN.sound = sound;
            mN.audioAttributes = audioAttributes;
            return this;
        }

        @Deprecated
        public Builder setVibrate(long[] pattern) {
            mN.vibrate = pattern;
            return this;
        }

        @Deprecated
        public Builder setLights(int argb, int onMs, int offMs) {
            mN.ledARGB = argb;
            mN.ledOnMS = onMs;
            mN.ledOffMS = offMs;
            if (onMs != 0 || offMs != 0) mN.flags |= FLAG_SHOW_LIGHTS;
            return this;
        }

        public Builder setOngoing(boolean ongoing) {
            setFlag(FLAG_ONGOING_EVENT, ongoing);
            return this;
        }

        public Builder setColorized(boolean colorize) {
            mN.extras.putBoolean(EXTRA_COLORIZED, colorize);
            return this;
        }

        public Builder setOnlyAlertOnce(boolean onlyAlertOnce) {
            setFlag(FLAG_ONLY_ALERT_ONCE, onlyAlertOnce);
            return this;
        }

        public Builder setAutoCancel(boolean autoCancel) {
            setFlag(FLAG_AUTO_CANCEL, autoCancel);
            return this;
        }

        public Builder setLocalOnly(boolean localOnly) {
            setFlag(FLAG_LOCAL_ONLY, localOnly);
            return this;
        }

        @Deprecated
        public Builder setDefaults(int defaults) {
            mN.defaults = defaults;
            return this;
        }

        @Deprecated
        public Builder setPriority(int pri) {
            mN.priority = pri;
            return this;
        }

        public Builder setCategory(String category) {
            mN.category = category;
            return this;
        }

        @Deprecated
        public Builder addPerson(String uri) {
            mPeople.add(uri);
            return this;
        }

        public Builder setGroup(String groupKey) {
            mN.mGroupKey = groupKey;
            return this;
        }

        public Builder setGroupSummary(boolean isGroupSummary) {
            setFlag(FLAG_GROUP_SUMMARY, isGroupSummary);
            return this;
        }

        public Builder setSortKey(String sortKey) {
            mN.mSortKey = sortKey;
            return this;
        }

        public Builder addExtras(Bundle extras) {
            if (extras != null) mUserExtras.putAll(extras);
            return this;
        }

        public Builder setExtras(Bundle extras) {
            mUserExtras.clear();
            if (extras != null) mUserExtras.putAll(extras);
            return this;
        }

        public Bundle getExtras() {
            return mUserExtras;
        }

        @Deprecated
        public Builder addAction(int icon, CharSequence title, PendingIntent intent) {
            mActions.add(new Action(icon, title, intent));
            return this;
        }

        public Builder addAction(Action action) {
            if (action != null) mActions.add(action);
            return this;
        }

        public Builder setActions(Action... actions) {
            mActions.clear();
            if (actions != null) {
                for (Action a : actions) if (a != null) mActions.add(a);
            }
            return this;
        }

        public Builder setStyle(Style style) {
            if (mStyle != style) {
                mStyle = style;
                if (style != null) style.setBuilder(this);
            }
            return this;
        }

        public Style getStyle() {
            return mStyle;
        }

        public Builder setVisibility(int visibility) {
            mN.visibility = visibility;
            return this;
        }

        public Builder setPublicVersion(Notification n) {
            mN.publicVersion = n != null ? n.clone() : null;
            return this;
        }

        public Builder setColor(int argb) {
            mN.color = argb;
            return this;
        }

        public Builder setChannelId(String channelId) {
            mN.mChannelId = channelId;
            return this;
        }

        public Builder setTimeoutAfter(long durationMs) {
            mN.mTimeout = durationMs;
            return this;
        }

        public Builder setShortcutId(String shortcutId) {
            mN.mShortcutId = shortcutId;
            return this;
        }

        public Builder setBadgeIconType(int icon) {
            mN.mBadgeIcon = icon;
            return this;
        }

        public Builder setGroupAlertBehavior(int groupAlertBehavior) {
            mN.mGroupAlertBehavior = groupAlertBehavior;
            return this;
        }

        public Builder setAllowSystemGeneratedContextualActions(boolean allowed) {
            mN.mAllowSystemGeneratedContextualActions = allowed;
            return this;
        }

        public Builder setForegroundServiceBehavior(int behavior) {
            return this;
        }

        private void setFlag(int mask, boolean value) {
            if (value) {
                mN.flags |= mask;
            } else {
                mN.flags &= ~mask;
            }
        }

        public Notification build() {
            Notification n = mN.clone();
            Bundle extras = new Bundle(mUserExtras);
            extras.putAll(mN.extras);
            if (!mPeople.isEmpty()) extras.putStringArray(EXTRA_PEOPLE, mPeople.toArray(new String[0]));
            if (mStyle != null) mStyle.addExtras(extras);
            n.extras = extras;
            n.actions = mActions.isEmpty() ? null : mActions.toArray(new Action[0]);
            return n;
        }

        @Deprecated
        public Notification getNotification() {
            return build();
        }
    }
}
