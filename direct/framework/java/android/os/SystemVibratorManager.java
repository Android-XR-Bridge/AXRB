package android.os;

/** The system's VibratorManager (hidden on Android too): there is no vibrator; an XR controller's haptics go through OpenXR. */
public final class SystemVibratorManager extends VibratorManager {
    private final Vibrator mVibrator = new Vibrator();

    public SystemVibratorManager() {}

    @Override
    public int[] getVibratorIds() {
        return new int[0];
    }

    @Override
    public Vibrator getVibrator(int vibratorId) {
        return mVibrator;
    }

    @Override
    public Vibrator getDefaultVibrator() {
        return mVibrator;
    }

    @Override
    public void cancel() {}
}
