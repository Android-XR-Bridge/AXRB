package android.media;

public final class PlaybackParams {
    public static final int AUDIO_FALLBACK_MODE_DEFAULT = 0;
    public static final int AUDIO_FALLBACK_MODE_MUTE = 1;
    public static final int AUDIO_FALLBACK_MODE_FAIL = 2;

    private Integer mFallback;
    private Float mPitch;
    private Float mSpeed;

    PlaybackParams copy() {
        final PlaybackParams p = new PlaybackParams();
        p.mFallback = mFallback;
        p.mPitch = mPitch;
        p.mSpeed = mSpeed;
        return p;
    }

    boolean hasSpeed() {
        return mSpeed != null;
    }

    public PlaybackParams allowDefaults() {
        if (mFallback == null) mFallback = AUDIO_FALLBACK_MODE_DEFAULT;
        if (mPitch == null) mPitch = 1f;
        if (mSpeed == null) mSpeed = 1f;
        return this;
    }

    private static <T> T set(T value) {
        if (value == null) throw new IllegalStateException("not set");
        return value;
    }

    public PlaybackParams setAudioFallbackMode(int audioFallbackMode) {
        mFallback = audioFallbackMode;
        return this;
    }

    public int getAudioFallbackMode() {
        return set(mFallback);
    }

    public PlaybackParams setPitch(float pitch) {
        if (pitch < 0) throw new IllegalArgumentException("pitch must not be negative");
        mPitch = pitch;
        return this;
    }

    public float getPitch() {
        return set(mPitch);
    }

    public PlaybackParams setSpeed(float speed) {
        mSpeed = speed;
        return this;
    }

    public float getSpeed() {
        return set(mSpeed);
    }
}
