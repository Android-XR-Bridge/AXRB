package android.media;

import android.os.Handler;

/** What an app asks AudioManager.requestAudioFocus() for. */
public final class AudioFocusRequest {
    private final int mGain;
    private final AudioAttributes mAttributes;
    private final AudioManager.OnAudioFocusChangeListener mListener;
    private final boolean mPausesWhenDucked;
    private final boolean mAcceptsDelay;

    private AudioFocusRequest(Builder b) {
        mGain = b.mGain;
        mAttributes = b.mAttributes;
        mListener = b.mListener;
        mPausesWhenDucked = b.mPausesWhenDucked;
        mAcceptsDelay = b.mAcceptsDelay;
    }

    public AudioAttributes getAudioAttributes() {
        return mAttributes;
    }

    public int getFocusGain() {
        return mGain;
    }

    public boolean willPauseWhenDucked() {
        return mPausesWhenDucked;
    }

    public boolean acceptsDelayedFocusGain() {
        return mAcceptsDelay;
    }

    public static final class Builder {
        private int mGain;
        private AudioAttributes mAttributes = new AudioAttributes.Builder().setUsage(AudioAttributes.USAGE_MEDIA).build();
        private AudioManager.OnAudioFocusChangeListener mListener;
        private boolean mPausesWhenDucked;
        private boolean mAcceptsDelay;

        public Builder(int focusGain) {
            setFocusGain(focusGain);
        }

        public Builder(AudioFocusRequest requestToCopy) {
            if (requestToCopy == null) throw new IllegalArgumentException("Illegal null AudioFocusRequest");
            mGain = requestToCopy.mGain;
            mAttributes = requestToCopy.mAttributes;
            mListener = requestToCopy.mListener;
            mPausesWhenDucked = requestToCopy.mPausesWhenDucked;
            mAcceptsDelay = requestToCopy.mAcceptsDelay;
        }

        public Builder setFocusGain(int focusGain) {
            if (focusGain < 1 || focusGain > 4) throw new IllegalArgumentException("Illegal audio focus gain type " + focusGain);
            mGain = focusGain;
            return this;
        }

        public Builder setOnAudioFocusChangeListener(AudioManager.OnAudioFocusChangeListener listener) {
            if (listener == null) throw new NullPointerException("Illegal null focus listener");
            mListener = listener;
            return this;
        }

        public Builder setOnAudioFocusChangeListener(AudioManager.OnAudioFocusChangeListener listener, Handler handler) {
            if (handler == null) throw new NullPointerException("Illegal null handler");
            return setOnAudioFocusChangeListener(listener);
        }

        public Builder setAudioAttributes(AudioAttributes attributes) {
            if (attributes == null) throw new NullPointerException("Illegal null AudioAttributes");
            mAttributes = attributes;
            return this;
        }

        public Builder setWillPauseWhenDucked(boolean pauseOnDuck) {
            mPausesWhenDucked = pauseOnDuck;
            return this;
        }

        public Builder setAcceptsDelayedFocusGain(boolean acceptsDelayedFocusGain) {
            mAcceptsDelay = acceptsDelayedFocusGain;
            return this;
        }

        public Builder setForceDucking(boolean forceDucking) {
            return this;
        }

        public AudioFocusRequest build() {
            if ((mAcceptsDelay || mPausesWhenDucked) && mListener == null) {
                throw new IllegalStateException("Can't use delayed focus or pause on duck without a listener");
            }
            return new AudioFocusRequest(this);
        }
    }
}
