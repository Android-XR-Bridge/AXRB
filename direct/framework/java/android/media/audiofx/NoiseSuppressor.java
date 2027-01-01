package android.media.audiofx;

public class NoiseSuppressor extends AudioEffect {
    private NoiseSuppressor() {}

    public static boolean isAvailable() {
        return false;
    }

    /** Null: not available. */
    public static NoiseSuppressor create(int audioSession) {
        return null;
    }
}
