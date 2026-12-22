package android.media.audiofx;

import java.util.UUID;

/** Effects of the audio hardware: there are none, which apps have to expect. */
public class AudioEffect {
    public static final int SUCCESS = 0;
    public static final int ERROR = -1;
    public static final int ERROR_NO_INIT = -3;
    public static final int ERROR_BAD_VALUE = -4;
    public static final int ERROR_INVALID_OPERATION = -5;
    public static final String EFFECT_INSERT = "Insert";
    public static final String EFFECT_AUXILIARY = "Auxiliary";
    public static final String EFFECT_PRE_PROCESSING = "Pre Processing";

    public static final UUID EFFECT_TYPE_AEC = UUID.fromString("7b491460-8d4d-11e0-bd61-0002a5d5c51b");
    public static final UUID EFFECT_TYPE_AGC = UUID.fromString("0a8abfe0-654c-11e0-ba26-0002a5d5c51b");
    public static final UUID EFFECT_TYPE_NS = UUID.fromString("58b4b260-8e06-11e0-aa8e-0002a5d5c51b");

    public static class Descriptor {
        public UUID type;
        public UUID uuid;
        public String connectMode;
        public String name;
        public String implementor;
    }

    AudioEffect() {}

    public static Descriptor[] queryEffects() {
        return new Descriptor[0];
    }

    public int setEnabled(boolean enabled) {
        return ERROR_INVALID_OPERATION;
    }

    public boolean getEnabled() {
        return false;
    }

    public boolean hasControl() {
        return false;
    }

    public int getId() {
        return 0;
    }

    public void release() {}
}
