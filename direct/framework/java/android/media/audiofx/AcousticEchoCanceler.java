package android.media.audiofx;

public class AcousticEchoCanceler extends AudioEffect {
    private AcousticEchoCanceler() {}

    public static boolean isAvailable() {
        return false;
    }

    /** Null: not available. */
    public static AcousticEchoCanceler create(int audioSession) {
        return null;
    }
}
