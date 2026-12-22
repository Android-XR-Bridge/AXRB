package android.media;

public final class AudioAttributes {
    public static final int CONTENT_TYPE_UNKNOWN = 0;
    public static final int CONTENT_TYPE_SPEECH = 1;
    public static final int CONTENT_TYPE_MUSIC = 2;
    public static final int CONTENT_TYPE_MOVIE = 3;
    public static final int CONTENT_TYPE_SONIFICATION = 4;

    public static final int USAGE_UNKNOWN = 0;
    public static final int USAGE_MEDIA = 1;
    public static final int USAGE_VOICE_COMMUNICATION = 2;
    public static final int USAGE_VOICE_COMMUNICATION_SIGNALLING = 3;
    public static final int USAGE_ALARM = 4;
    public static final int USAGE_NOTIFICATION = 5;
    public static final int USAGE_NOTIFICATION_RINGTONE = 6;
    public static final int USAGE_NOTIFICATION_EVENT = 10;
    public static final int USAGE_ASSISTANCE_ACCESSIBILITY = 11;
    public static final int USAGE_ASSISTANCE_NAVIGATION_GUIDANCE = 12;
    public static final int USAGE_ASSISTANCE_SONIFICATION = 13;
    public static final int USAGE_GAME = 14;
    public static final int USAGE_ASSISTANT = 16;

    public static final int FLAG_AUDIBILITY_ENFORCED = 0x1;
    public static final int FLAG_HW_AV_SYNC = 0x10;
    public static final int FLAG_LOW_LATENCY = 0x100;

    public static final int ALLOW_CAPTURE_BY_ALL = 1;
    public static final int ALLOW_CAPTURE_BY_SYSTEM = 2;
    public static final int ALLOW_CAPTURE_BY_NONE = 3;

    private final int mUsage;
    private final int mContentType;
    private final int mFlags;
    private final int mCapturePolicy;

    private AudioAttributes(int usage, int contentType, int flags, int capturePolicy) {
        mUsage = usage;
        mContentType = contentType;
        mFlags = flags;
        mCapturePolicy = capturePolicy;
    }

    public int getUsage() {
        return mUsage;
    }

    public int getContentType() {
        return mContentType;
    }

    public int getFlags() {
        return mFlags;
    }

    public int getAllowedCapturePolicy() {
        return mCapturePolicy;
    }

    public int getVolumeControlStream() {
        switch (mUsage) {
            case USAGE_VOICE_COMMUNICATION:
                return AudioManager.STREAM_VOICE_CALL;
            case USAGE_ALARM:
                return AudioManager.STREAM_ALARM;
            case USAGE_NOTIFICATION:
            case USAGE_NOTIFICATION_EVENT:
                return AudioManager.STREAM_NOTIFICATION;
            case USAGE_NOTIFICATION_RINGTONE:
                return AudioManager.STREAM_RING;
            case USAGE_ASSISTANCE_SONIFICATION:
                return AudioManager.STREAM_SYSTEM;
            default:
                return AudioManager.STREAM_MUSIC;
        }
    }

    @Override
    public boolean equals(Object o) {
        if (!(o instanceof AudioAttributes)) return false;
        AudioAttributes a = (AudioAttributes) o;
        return a.mUsage == mUsage && a.mContentType == mContentType && a.mFlags == mFlags && a.mCapturePolicy == mCapturePolicy;
    }

    @Override
    public int hashCode() {
        return ((mUsage * 31 + mContentType) * 31 + mFlags) * 31 + mCapturePolicy;
    }

    @Override
    public String toString() {
        return "AudioAttributes: usage=" + mUsage + " content=" + mContentType + " flags=0x" + Integer.toHexString(mFlags);
    }

    public static class Builder {
        private int mUsage = USAGE_UNKNOWN;
        private int mContentType = CONTENT_TYPE_UNKNOWN;
        private int mFlags;
        private int mCapturePolicy = ALLOW_CAPTURE_BY_ALL;

        public Builder() {}

        public Builder(AudioAttributes aa) {
            mUsage = aa.mUsage;
            mContentType = aa.mContentType;
            mFlags = aa.mFlags;
            mCapturePolicy = aa.mCapturePolicy;
        }

        public Builder setUsage(int usage) {
            mUsage = usage;
            return this;
        }

        public Builder setContentType(int contentType) {
            mContentType = contentType;
            return this;
        }

        public Builder setFlags(int flags) {
            mFlags |= flags;
            return this;
        }

        public Builder setAllowedCapturePolicy(int capturePolicy) {
            mCapturePolicy = capturePolicy;
            return this;
        }

        public Builder setLegacyStreamType(int streamType) {
            switch (streamType) {
                case AudioManager.STREAM_VOICE_CALL:
                    mUsage = USAGE_VOICE_COMMUNICATION;
                    mContentType = CONTENT_TYPE_SPEECH;
                    break;
                case AudioManager.STREAM_ALARM:
                    mUsage = USAGE_ALARM;
                    mContentType = CONTENT_TYPE_SONIFICATION;
                    break;
                case AudioManager.STREAM_NOTIFICATION:
                    mUsage = USAGE_NOTIFICATION;
                    mContentType = CONTENT_TYPE_SONIFICATION;
                    break;
                case AudioManager.STREAM_RING:
                    mUsage = USAGE_NOTIFICATION_RINGTONE;
                    mContentType = CONTENT_TYPE_SONIFICATION;
                    break;
                case AudioManager.STREAM_SYSTEM:
                    mUsage = USAGE_ASSISTANCE_SONIFICATION;
                    mContentType = CONTENT_TYPE_SONIFICATION;
                    break;
                default:
                    mUsage = USAGE_MEDIA;
                    mContentType = CONTENT_TYPE_MUSIC;
                    break;
            }
            return this;
        }

        public AudioAttributes build() {
            return new AudioAttributes(mUsage, mContentType, mFlags, mCapturePolicy);
        }
    }
}
