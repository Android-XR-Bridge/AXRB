package android.media;

import java.io.IOException;

/** The names of audio sources. Recording to a file is not possible: there are no encoders. */
public class MediaRecorder {
    public static final class AudioSource {
        public static final int DEFAULT = 0;
        public static final int MIC = 1;
        public static final int VOICE_UPLINK = 2;
        public static final int VOICE_DOWNLINK = 3;
        public static final int VOICE_CALL = 4;
        public static final int CAMCORDER = 5;
        public static final int VOICE_RECOGNITION = 6;
        public static final int VOICE_COMMUNICATION = 7;
        public static final int REMOTE_SUBMIX = 8;
        public static final int UNPROCESSED = 9;
        public static final int VOICE_PERFORMANCE = 10;

        private AudioSource() {}
    }

    public static final int getAudioSourceMax() {
        return AudioSource.VOICE_PERFORMANCE;
    }

    public MediaRecorder() {}

    public MediaRecorder(android.content.Context context) {}

    public void setAudioSource(int audioSource) {}

    public void setVideoSource(int videoSource) {}

    public void setOutputFormat(int outputFormat) {}

    public void setAudioEncoder(int audioEncoder) {}

    public void setVideoEncoder(int videoEncoder) {}

    public void setAudioSamplingRate(int samplingRate) {}

    public void setAudioChannels(int numChannels) {}

    public void setAudioEncodingBitRate(int bitRate) {}

    public void setOutputFile(String path) {}

    public void setOutputFile(java.io.FileDescriptor fd) {}

    public void setOutputFile(java.io.File file) {}

    public void prepare() throws IOException {
        throw new IOException("prepare failed: there are no encoders");
    }

    public void start() {
        throw new IllegalStateException("not prepared");
    }

    public void stop() {
        throw new IllegalStateException("not started");
    }

    public int getMaxAmplitude() {
        return 0;
    }

    public void reset() {}

    public void release() {}
}
