package android.media;

/** The device's speakers (and microphone), its only audio devices. */
public final class AudioDeviceInfo {
    public static final int TYPE_UNKNOWN = 0;
    public static final int TYPE_BUILTIN_EARPIECE = 1;
    public static final int TYPE_BUILTIN_SPEAKER = 2;
    public static final int TYPE_WIRED_HEADSET = 3;
    public static final int TYPE_WIRED_HEADPHONES = 4;
    public static final int TYPE_BLUETOOTH_SCO = 7;
    public static final int TYPE_BLUETOOTH_A2DP = 8;
    public static final int TYPE_USB_DEVICE = 11;
    public static final int TYPE_BUILTIN_MIC = 15;
    public static final int TYPE_USB_HEADSET = 22;

    private final int mId;
    private final int mType;
    private final boolean mSink;

    AudioDeviceInfo() {
        this(1, TYPE_BUILTIN_SPEAKER, true);
    }

    AudioDeviceInfo(int id, int type, boolean sink) {
        mId = id;
        mType = type;
        mSink = sink;
    }

    public int getType() {
        return mType;
    }

    public int getId() {
        return mId;
    }

    public CharSequence getProductName() {
        return android.os.Build.MODEL;
    }

    public String getAddress() {
        return "";
    }

    public boolean isSink() {
        return mSink;
    }

    public boolean isSource() {
        return !mSink;
    }

    public int[] getSampleRates() {
        return new int[] {48000};
    }

    public int[] getChannelCounts() {
        return mSink ? new int[] {2} : new int[] {1};
    }

    public int[] getChannelMasks() {
        return mSink ? new int[] {AudioFormat.CHANNEL_OUT_STEREO} : new int[] {AudioFormat.CHANNEL_IN_MONO};
    }

    public int[] getEncodings() {
        return new int[] {AudioFormat.ENCODING_PCM_16BIT, AudioFormat.ENCODING_PCM_FLOAT};
    }
}
