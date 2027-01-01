package android.app;

import android.media.AudioAttributes;
import android.net.Uri;
import android.os.Parcel;
import android.os.Parcelable;
import android.text.TextUtils;
import java.util.Arrays;
import java.util.Objects;

public final class NotificationChannel implements Parcelable {
    public static final String DEFAULT_CHANNEL_ID = "miscellaneous";

    public static final Parcelable.Creator<NotificationChannel> CREATOR = new Parcelable.Creator<NotificationChannel>() {
        public NotificationChannel createFromParcel(Parcel in) {
            NotificationChannel c = new NotificationChannel(in.readString(), in.readCharSequence(), in.readInt());
            c.mDesc = in.readString();
            c.mGroup = in.readString();
            c.mShowBadge = in.readBoolean();
            String sound = in.readString();
            c.mSound = sound != null ? Uri.parse(sound) : null;
            c.mLights = in.readBoolean();
            c.mLightColor = in.readInt();
            c.mVibration = in.readBoolean();
            c.mVibrationPattern = in.createLongArray();
            c.mBypassDnd = in.readBoolean();
            c.mLockscreenVisibility = in.readInt();
            c.mAllowBubbles = in.readBoolean();
            c.mParentId = in.readString();
            c.mConversationId = in.readString();
            c.mBlockable = in.readBoolean();
            return c;
        }

        public NotificationChannel[] newArray(int size) {
            return new NotificationChannel[size];
        }
    };

    private final String mId;
    private CharSequence mName;
    private int mImportance;
    private String mDesc;
    private String mGroup;
    private boolean mShowBadge = true;
    private Uri mSound = Uri.parse("content://settings/system/notification_sound"); // Settings default
    private AudioAttributes mAudioAttributes = Notification.AUDIO_ATTRIBUTES_DEFAULT;
    private boolean mLights;
    private int mLightColor;
    private boolean mVibration;
    private long[] mVibrationPattern;
    private boolean mBypassDnd;
    private int mLockscreenVisibility = -1000; // VISIBILITY_NO_OVERRIDE
    private boolean mAllowBubbles = true;
    private String mParentId;
    private String mConversationId;
    private boolean mBlockable;

    public NotificationChannel(String id, CharSequence name, int importance) {
        if (id == null) throw new IllegalArgumentException("id must not be null");
        if (importance < NotificationManager.IMPORTANCE_NONE || importance > NotificationManager.IMPORTANCE_MAX) {
            throw new IllegalArgumentException("Invalid importance level");
        }
        mId = id;
        mName = name;
        mImportance = importance;
    }

    public String getId() {
        return mId;
    }

    public CharSequence getName() {
        return mName;
    }

    public void setName(CharSequence name) {
        mName = name;
    }

    public String getDescription() {
        return mDesc;
    }

    public void setDescription(String description) {
        mDesc = description;
    }

    public int getImportance() {
        return mImportance;
    }

    public void setImportance(int importance) {
        mImportance = importance;
    }

    public String getGroup() {
        return mGroup;
    }

    public void setGroup(String groupId) {
        mGroup = groupId;
    }

    public boolean canShowBadge() {
        return mShowBadge;
    }

    public void setShowBadge(boolean showBadge) {
        mShowBadge = showBadge;
    }

    public Uri getSound() {
        return mSound;
    }

    public AudioAttributes getAudioAttributes() {
        return mAudioAttributes;
    }

    public void setSound(Uri sound, AudioAttributes audioAttributes) {
        mSound = sound;
        mAudioAttributes = audioAttributes;
    }

    public boolean shouldShowLights() {
        return mLights;
    }

    public void enableLights(boolean lights) {
        mLights = lights;
    }

    public int getLightColor() {
        return mLightColor;
    }

    public void setLightColor(int argb) {
        mLightColor = argb;
    }

    public boolean shouldVibrate() {
        return mVibration;
    }

    public void enableVibration(boolean vibration) {
        mVibration = vibration;
    }

    public long[] getVibrationPattern() {
        return mVibrationPattern;
    }

    public void setVibrationPattern(long[] vibrationPattern) {
        mVibration = vibrationPattern != null && vibrationPattern.length > 0;
        mVibrationPattern = vibrationPattern;
    }

    public boolean canBypassDnd() {
        return mBypassDnd;
    }

    public void setBypassDnd(boolean bypassDnd) {
        mBypassDnd = bypassDnd;
    }

    public int getLockscreenVisibility() {
        return mLockscreenVisibility;
    }

    public void setLockscreenVisibility(int lockscreenVisibility) {
        mLockscreenVisibility = lockscreenVisibility;
    }

    public boolean canBubble() {
        return mAllowBubbles;
    }

    public void setAllowBubbles(boolean allowBubbles) {
        mAllowBubbles = allowBubbles;
    }

    public void setConversationId(String parentChannelId, String conversationId) {
        mParentId = parentChannelId;
        mConversationId = conversationId;
    }

    public String getParentChannelId() {
        return mParentId;
    }

    public String getConversationId() {
        return mConversationId;
    }

    public boolean isConversation() {
        return !TextUtils.isEmpty(mConversationId);
    }

    public boolean isImportantConversation() {
        return false;
    }

    public boolean isDemoted() {
        return false;
    }

    public boolean hasUserSetImportance() {
        return false;
    }

    public boolean hasUserSetSound() {
        return false;
    }

    public boolean isBlockable() {
        return mBlockable;
    }

    public void setBlockable(boolean blockable) {
        mBlockable = blockable;
    }

    public int describeContents() {
        return 0;
    }

    public void writeToParcel(Parcel dest, int flags) {
        dest.writeString(mId);
        dest.writeCharSequence(mName);
        dest.writeInt(mImportance);
        dest.writeString(mDesc);
        dest.writeString(mGroup);
        dest.writeBoolean(mShowBadge);
        dest.writeString(mSound != null ? mSound.toString() : null);
        dest.writeBoolean(mLights);
        dest.writeInt(mLightColor);
        dest.writeBoolean(mVibration);
        dest.writeLongArray(mVibrationPattern);
        dest.writeBoolean(mBypassDnd);
        dest.writeInt(mLockscreenVisibility);
        dest.writeBoolean(mAllowBubbles);
        dest.writeString(mParentId);
        dest.writeString(mConversationId);
        dest.writeBoolean(mBlockable);
    }

    @Override
    public boolean equals(Object o) {
        if (this == o) return true;
        if (!(o instanceof NotificationChannel)) return false;
        NotificationChannel c = (NotificationChannel) o;
        return mId.equals(c.mId) && mImportance == c.mImportance && mShowBadge == c.mShowBadge
                && mLights == c.mLights && mLightColor == c.mLightColor && mVibration == c.mVibration
                && mBypassDnd == c.mBypassDnd && mLockscreenVisibility == c.mLockscreenVisibility
                && mAllowBubbles == c.mAllowBubbles && mBlockable == c.mBlockable
                && Objects.equals(mName != null ? mName.toString() : null, c.mName != null ? c.mName.toString() : null)
                && Objects.equals(mDesc, c.mDesc) && Objects.equals(mGroup, c.mGroup)
                && Objects.equals(mSound, c.mSound) && Arrays.equals(mVibrationPattern, c.mVibrationPattern)
                && Objects.equals(mParentId, c.mParentId) && Objects.equals(mConversationId, c.mConversationId);
    }

    @Override
    public int hashCode() {
        return Objects.hash(mId, mImportance, mDesc, mGroup);
    }

    @Override
    public String toString() {
        return "NotificationChannel{mId='" + mId + "', mName=" + mName + ", mImportance=" + mImportance
                + ", mDescription=" + mDesc + ", mGroup=" + mGroup + "}";
    }
}
