package android.media;

import android.os.Parcel;
import android.os.Parcelable;

public final class AudioFormat implements Parcelable {
    public static final int CHANNEL_CONFIGURATION_DEFAULT = 1;
    public static final int CHANNEL_CONFIGURATION_INVALID = 0;
    public static final int CHANNEL_CONFIGURATION_MONO = 2;
    public static final int CHANNEL_CONFIGURATION_STEREO = 3;
    public static final int CHANNEL_INVALID = 0;
    public static final int CHANNEL_IN_BACK = 32;
    public static final int CHANNEL_IN_BACK_PROCESSED = 512;
    public static final int CHANNEL_IN_DEFAULT = 1;
    public static final int CHANNEL_IN_FRONT = 16;
    public static final int CHANNEL_IN_FRONT_PROCESSED = 256;
    public static final int CHANNEL_IN_LEFT = 4;
    public static final int CHANNEL_IN_LEFT_PROCESSED = 64;
    public static final int CHANNEL_IN_MONO = 16;
    public static final int CHANNEL_IN_PRESSURE = 1024;
    public static final int CHANNEL_IN_RIGHT = 8;
    public static final int CHANNEL_IN_RIGHT_PROCESSED = 128;
    public static final int CHANNEL_IN_STEREO = 12;
    public static final int CHANNEL_IN_VOICE_DNLINK = 32768;
    public static final int CHANNEL_IN_VOICE_UPLINK = 16384;
    public static final int CHANNEL_IN_X_AXIS = 2048;
    public static final int CHANNEL_IN_Y_AXIS = 4096;
    public static final int CHANNEL_IN_Z_AXIS = 8192;
    public static final int CHANNEL_OUT_5POINT1 = 252;
    public static final int CHANNEL_OUT_5POINT1POINT2 = 3145980;
    public static final int CHANNEL_OUT_5POINT1POINT4 = 737532;
    public static final int CHANNEL_OUT_6POINT1 = 1276;
    public static final int CHANNEL_OUT_7POINT1 = 1020;
    public static final int CHANNEL_OUT_7POINT1POINT2 = 3152124;
    public static final int CHANNEL_OUT_7POINT1POINT4 = 743676;
    public static final int CHANNEL_OUT_7POINT1_SURROUND = 6396;
    public static final int CHANNEL_OUT_9POINT1POINT4 = 202070268;
    public static final int CHANNEL_OUT_9POINT1POINT6 = 205215996;
    public static final int CHANNEL_OUT_BACK_CENTER = 1024;
    public static final int CHANNEL_OUT_BACK_LEFT = 64;
    public static final int CHANNEL_OUT_BACK_RIGHT = 128;
    public static final int CHANNEL_OUT_BOTTOM_FRONT_CENTER = 8388608;
    public static final int CHANNEL_OUT_BOTTOM_FRONT_LEFT = 4194304;
    public static final int CHANNEL_OUT_BOTTOM_FRONT_RIGHT = 16777216;
    public static final int CHANNEL_OUT_DEFAULT = 1;
    public static final int CHANNEL_OUT_FRONT_CENTER = 16;
    public static final int CHANNEL_OUT_FRONT_LEFT = 4;
    public static final int CHANNEL_OUT_FRONT_LEFT_OF_CENTER = 256;
    public static final int CHANNEL_OUT_FRONT_RIGHT = 8;
    public static final int CHANNEL_OUT_FRONT_RIGHT_OF_CENTER = 512;
    public static final int CHANNEL_OUT_FRONT_WIDE_LEFT = 67108864;
    public static final int CHANNEL_OUT_FRONT_WIDE_RIGHT = 134217728;
    public static final int CHANNEL_OUT_LOW_FREQUENCY = 32;
    public static final int CHANNEL_OUT_LOW_FREQUENCY_2 = 33554432;
    public static final int CHANNEL_OUT_MONO = 4;
    public static final int CHANNEL_OUT_QUAD = 204;
    public static final int CHANNEL_OUT_SIDE_LEFT = 2048;
    public static final int CHANNEL_OUT_SIDE_RIGHT = 4096;
    public static final int CHANNEL_OUT_STEREO = 12;
    public static final int CHANNEL_OUT_SURROUND = 1052;
    public static final int CHANNEL_OUT_TOP_BACK_CENTER = 262144;
    public static final int CHANNEL_OUT_TOP_BACK_LEFT = 131072;
    public static final int CHANNEL_OUT_TOP_BACK_RIGHT = 524288;
    public static final int CHANNEL_OUT_TOP_CENTER = 8192;
    public static final int CHANNEL_OUT_TOP_FRONT_CENTER = 32768;
    public static final int CHANNEL_OUT_TOP_FRONT_LEFT = 16384;
    public static final int CHANNEL_OUT_TOP_FRONT_RIGHT = 65536;
    public static final int CHANNEL_OUT_TOP_SIDE_LEFT = 1048576;
    public static final int CHANNEL_OUT_TOP_SIDE_RIGHT = 2097152;
    public static final int ENCODING_AAC_ELD = 15;
    public static final int ENCODING_AAC_HE_V1 = 11;
    public static final int ENCODING_AAC_HE_V2 = 12;
    public static final int ENCODING_AAC_LC = 10;
    public static final int ENCODING_AAC_XHE = 16;
    public static final int ENCODING_AC3 = 5;
    public static final int ENCODING_AC4 = 17;
    public static final int ENCODING_DEFAULT = 1;
    public static final int ENCODING_DOLBY_MAT = 19;
    public static final int ENCODING_DOLBY_TRUEHD = 14;
    public static final int ENCODING_DRA = 28;
    public static final int ENCODING_DSD = 31;
    public static final int ENCODING_DTS = 7;
    public static final int ENCODING_DTS_HD = 8;
    public static final int ENCODING_DTS_HD_MA = 29;
    public static final int ENCODING_DTS_UHD = 27;
    public static final int ENCODING_DTS_UHD_P1 = 27;
    public static final int ENCODING_DTS_UHD_P2 = 30;
    public static final int ENCODING_E_AC3 = 6;
    public static final int ENCODING_E_AC3_JOC = 18;
    public static final int ENCODING_IAMF_BASE_ENHANCED_PROFILE_AAC = 42;
    public static final int ENCODING_IAMF_BASE_ENHANCED_PROFILE_FLAC = 43;
    public static final int ENCODING_IAMF_BASE_ENHANCED_PROFILE_OPUS = 41;
    public static final int ENCODING_IAMF_BASE_ENHANCED_PROFILE_PCM = 44;
    public static final int ENCODING_IAMF_BASE_PROFILE_AAC = 38;
    public static final int ENCODING_IAMF_BASE_PROFILE_FLAC = 39;
    public static final int ENCODING_IAMF_BASE_PROFILE_OPUS = 37;
    public static final int ENCODING_IAMF_BASE_PROFILE_PCM = 40;
    public static final int ENCODING_IAMF_SIMPLE_PROFILE_AAC = 34;
    public static final int ENCODING_IAMF_SIMPLE_PROFILE_FLAC = 35;
    public static final int ENCODING_IAMF_SIMPLE_PROFILE_OPUS = 33;
    public static final int ENCODING_IAMF_SIMPLE_PROFILE_PCM = 36;
    public static final int ENCODING_IEC61937 = 13;
    public static final int ENCODING_INVALID = 0;
    public static final int ENCODING_MP3 = 9;
    public static final int ENCODING_MPEGH_BL_L3 = 23;
    public static final int ENCODING_MPEGH_BL_L4 = 24;
    public static final int ENCODING_MPEGH_LC_L3 = 25;
    public static final int ENCODING_MPEGH_LC_L4 = 26;
    public static final int ENCODING_OPUS = 20;
    public static final int ENCODING_PCM_16BIT = 2;
    public static final int ENCODING_PCM_24BIT_PACKED = 21;
    public static final int ENCODING_PCM_32BIT = 22;
    public static final int ENCODING_PCM_8BIT = 3;
    public static final int ENCODING_PCM_FLOAT = 4;
    public static final int SAMPLE_RATE_UNSPECIFIED = 0;

    public static final Parcelable.Creator<AudioFormat> CREATOR = new Parcelable.Creator<AudioFormat>() {
        @Override
        public AudioFormat createFromParcel(Parcel in) {
            return new AudioFormat(in.readInt(), in.readInt(), in.readInt(), in.readInt());
        }

        @Override
        public AudioFormat[] newArray(int size) {
            return new AudioFormat[size];
        }
    };

    private final int mEncoding;
    private final int mRate;
    private final int mMask;
    private final int mIndexMask;

    private AudioFormat(int encoding, int rate, int mask, int indexMask) {
        mEncoding = encoding;
        mRate = rate;
        mMask = mask;
        mIndexMask = indexMask;
    }

    /** Hidden: how many channels a CHANNEL_OUT_* mask or an old CHANNEL_CONFIGURATION_* has. */
    static int channels(int mask) {
        if (mask == CHANNEL_CONFIGURATION_MONO || mask == CHANNEL_OUT_DEFAULT) return 1;
        if (mask == CHANNEL_CONFIGURATION_STEREO) return 2;
        return Integer.bitCount(mask);
    }

    /** Hidden: bytes of a sample, 0 for encodings that are not PCM. */
    static int sampleBytes(int encoding) {
        switch (encoding) {
            case ENCODING_PCM_8BIT:
                return 1;
            case ENCODING_PCM_16BIT:
            case ENCODING_DEFAULT:
                return 2;
            case ENCODING_PCM_24BIT_PACKED:
                return 3;
            case ENCODING_PCM_32BIT:
            case ENCODING_PCM_FLOAT:
                return 4;
            default:
                return 0;
        }
    }

    public int getEncoding() {
        return mEncoding;
    }

    public int getSampleRate() {
        return mRate;
    }

    public int getChannelMask() {
        return mMask;
    }

    public int getChannelIndexMask() {
        return mIndexMask;
    }

    public int getChannelCount() {
        return mIndexMask != 0 ? Integer.bitCount(mIndexMask) : mMask != 0 ? channels(mMask) : 0;
    }

    public int getFrameSizeInBytes() {
        return Math.max(1, sampleBytes(mEncoding) * getChannelCount());
    }

    @Override
    public boolean equals(Object o) {
        if (!(o instanceof AudioFormat)) return false;
        final AudioFormat f = (AudioFormat) o;
        return f.mEncoding == mEncoding && f.mRate == mRate && f.mMask == mMask && f.mIndexMask == mIndexMask;
    }

    @Override
    public int hashCode() {
        return java.util.Objects.hash(mEncoding, mRate, mMask, mIndexMask);
    }

    @Override
    public String toString() {
        return "AudioFormat: encoding=" + mEncoding + " chan=" + getChannelCount() + " rate=" + mRate;
    }

    @Override
    public int describeContents() {
        return 0;
    }

    @Override
    public void writeToParcel(Parcel dest, int flags) {
        dest.writeInt(mEncoding);
        dest.writeInt(mRate);
        dest.writeInt(mMask);
        dest.writeInt(mIndexMask);
    }

    public static class Builder {
        private int mEncoding = ENCODING_PCM_16BIT;
        private int mRate;
        private int mMask;
        private int mIndexMask;

        public Builder() {}

        public Builder(AudioFormat af) {
            mEncoding = af.mEncoding;
            mRate = af.mRate;
            mMask = af.mMask;
            mIndexMask = af.mIndexMask;
        }

        public AudioFormat build() {
            return new AudioFormat(mEncoding, mRate, mMask, mIndexMask);
        }

        public Builder setEncoding(int encoding) {
            mEncoding = encoding == ENCODING_DEFAULT ? ENCODING_PCM_16BIT : encoding;
            return this;
        }

        public Builder setChannelMask(int channelMask) {
            mMask = channelMask;
            return this;
        }

        public Builder setChannelIndexMask(int channelIndexMask) {
            mIndexMask = channelIndexMask;
            return this;
        }

        public Builder setSampleRate(int sampleRate) {
            if (sampleRate != SAMPLE_RATE_UNSPECIFIED && (sampleRate < 4000 || sampleRate > 768000)) {
                throw new IllegalArgumentException("Invalid sample rate " + sampleRate);
            }
            mRate = sampleRate;
            return this;
        }
    }
}
