package android.media.audiofx;

public class AutomaticGainControl extends AudioEffect {
    private AutomaticGainControl() {}

    public static boolean isAvailable() {
        return false;
    }

    /** Null: not available. */
    public static AutomaticGainControl create(int audioSession) {
        return null;
    }
}
