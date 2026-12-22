package android.media;

import com.axrb.runtime.MediaHost;

/** The host's decoders. */
public final class MediaCodecList {
    public static final int REGULAR_CODECS = 0;
    public static final int ALL_CODECS = 1;

    private static MediaCodecInfo[] sCodecs;

    static synchronized MediaCodecInfo[] all() {
        if (sCodecs == null) {
            final String[] types = MediaHost.codecTypes();
            sCodecs = new MediaCodecInfo[types.length];
            for (int i = 0; i < types.length; i++) sCodecs[i] = new MediaCodecInfo(types[i]);
        }
        return sCodecs;
    }

    public MediaCodecList(int kind) {}

    public static int getCodecCount() {
        return all().length;
    }

    public static MediaCodecInfo getCodecInfoAt(int index) {
        if (index < 0 || index >= all().length) throw new IllegalArgumentException();
        return all()[index];
    }

    public MediaCodecInfo[] getCodecInfos() {
        return all().clone();
    }

    public String findDecoderForFormat(MediaFormat format) {
        final String mime = format.getString(MediaFormat.KEY_MIME);
        for (MediaCodecInfo info : all()) {
            if (info.getSupportedTypes()[0].equalsIgnoreCase(mime)
                    && info.getCapabilitiesForType(mime).isFormatSupported(format)) {
                return info.getName();
            }
        }
        return null;
    }

    public String findEncoderForFormat(MediaFormat format) {
        return null;
    }
}
