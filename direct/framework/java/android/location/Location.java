package android.location;

import android.os.Bundle;
import android.os.Parcel;
import android.os.Parcelable;
import android.os.SystemClock;
import java.text.DecimalFormat;
import java.util.Locale;
import java.util.Objects;
import java.util.StringTokenizer;

/**
 * A place with what else is known about it. There are no location providers
 * here (see {@link LocationManager}), so each of them was made by the app,
 * which has to get back everything that it put in.
 */
public class Location implements Parcelable {
    /** The values that a location may have or not: the place in mOptional and the bit in mPresent. */
    private static final int ALTITUDE = 0;
    private static final int SPEED = 1;
    private static final int BEARING = 2;
    private static final int ACCURACY = 3;
    private static final int VERTICAL_ACCURACY = 4;
    private static final int SPEED_ACCURACY = 5;
    private static final int BEARING_ACCURACY = 6;
    private static final int TIME_UNCERTAINTY = 7;
    private static final int MSL_ALTITUDE = 8;
    private static final int MSL_ALTITUDE_ACCURACY = 9;
    private static final int OPTIONAL_VALUES = 10;

    public static final Parcelable.Creator<Location> CREATOR = new Parcelable.Creator<Location>() {
        @Override
        public Location createFromParcel(Parcel in) {
            final Location location = new Location(in.readString());
            location.mTime = in.readLong();
            location.mElapsedRealtimeNanos = in.readLong();
            location.mLatitude = in.readDouble();
            location.mLongitude = in.readDouble();
            location.mMock = in.readInt() != 0;
            location.mPresent = in.readInt();
            for (int i = 0; i < OPTIONAL_VALUES; i++) {
                if (location.has(i)) location.mOptional[i] = in.readDouble();
            }
            location.mExtras = in.readBundle();
            return location;
        }

        @Override
        public Location[] newArray(int size) {
            return new Location[size];
        }
    };

    private String mProvider;
    private double mLatitude;
    private double mLongitude;
    private long mTime;
    private long mElapsedRealtimeNanos;
    private boolean mMock;
    private Bundle mExtras;
    /** Doubles hold every float exactly. A value stays when it is removed, as on Android. */
    private final double[] mOptional = new double[OPTIONAL_VALUES];
    private int mPresent;

    public Location(String provider) {
        mProvider = provider;
    }

    public Location(Location location) {
        set(location);
    }

    public void set(Location location) {
        mProvider = location.mProvider;
        mLatitude = location.mLatitude;
        mLongitude = location.mLongitude;
        mTime = location.mTime;
        mElapsedRealtimeNanos = location.mElapsedRealtimeNanos;
        mMock = location.mMock;
        mPresent = location.mPresent;
        System.arraycopy(location.mOptional, 0, mOptional, 0, OPTIONAL_VALUES);
        setExtras(location.mExtras);
    }

    public void reset() {
        set(new Location((String) null));
    }

    private boolean has(int value) {
        return (mPresent & 1 << value) != 0;
    }

    private void put(int value, double to) {
        mOptional[value] = to;
        mPresent |= 1 << value;
    }

    private void remove(int value) {
        mPresent &= ~(1 << value);
    }

    public String getProvider() {
        return mProvider;
    }

    public void setProvider(String provider) {
        mProvider = provider;
    }

    public double getLatitude() {
        return mLatitude;
    }

    public void setLatitude(double latitude) {
        mLatitude = latitude;
    }

    public double getLongitude() {
        return mLongitude;
    }

    public void setLongitude(double longitude) {
        mLongitude = longitude;
    }

    public long getTime() {
        return mTime;
    }

    public void setTime(long time) {
        mTime = time;
    }

    public long getElapsedRealtimeNanos() {
        return mElapsedRealtimeNanos;
    }

    public void setElapsedRealtimeNanos(long time) {
        mElapsedRealtimeNanos = time;
    }

    public long getElapsedRealtimeMillis() {
        return mElapsedRealtimeNanos / 1_000_000;
    }

    public long getElapsedRealtimeAgeMillis() {
        return getElapsedRealtimeAgeMillis(SystemClock.elapsedRealtime());
    }

    public long getElapsedRealtimeAgeMillis(long referenceRealtimeMs) {
        return referenceRealtimeMs - getElapsedRealtimeMillis();
    }

    public boolean hasElapsedRealtimeUncertaintyNanos() {
        return has(TIME_UNCERTAINTY);
    }

    public double getElapsedRealtimeUncertaintyNanos() {
        return mOptional[TIME_UNCERTAINTY];
    }

    public void setElapsedRealtimeUncertaintyNanos(double nanos) {
        put(TIME_UNCERTAINTY, nanos);
    }

    public void removeElapsedRealtimeUncertaintyNanos() {
        remove(TIME_UNCERTAINTY);
    }

    public boolean hasAccuracy() {
        return has(ACCURACY);
    }

    public float getAccuracy() {
        return (float) mOptional[ACCURACY];
    }

    public void setAccuracy(float meters) {
        put(ACCURACY, meters);
    }

    public void removeAccuracy() {
        remove(ACCURACY);
    }

    public boolean hasAltitude() {
        return has(ALTITUDE);
    }

    public double getAltitude() {
        return mOptional[ALTITUDE];
    }

    public void setAltitude(double meters) {
        put(ALTITUDE, meters);
    }

    public void removeAltitude() {
        remove(ALTITUDE);
    }

    public boolean hasVerticalAccuracy() {
        return has(VERTICAL_ACCURACY);
    }

    public float getVerticalAccuracyMeters() {
        return (float) mOptional[VERTICAL_ACCURACY];
    }

    public void setVerticalAccuracyMeters(float meters) {
        put(VERTICAL_ACCURACY, meters);
    }

    public void removeVerticalAccuracy() {
        remove(VERTICAL_ACCURACY);
    }

    public boolean hasSpeed() {
        return has(SPEED);
    }

    public float getSpeed() {
        return (float) mOptional[SPEED];
    }

    public void setSpeed(float metersPerSecond) {
        put(SPEED, metersPerSecond);
    }

    public void removeSpeed() {
        remove(SPEED);
    }

    public boolean hasSpeedAccuracy() {
        return has(SPEED_ACCURACY);
    }

    public float getSpeedAccuracyMetersPerSecond() {
        return (float) mOptional[SPEED_ACCURACY];
    }

    public void setSpeedAccuracyMetersPerSecond(float metersPerSecond) {
        put(SPEED_ACCURACY, metersPerSecond);
    }

    public void removeSpeedAccuracy() {
        remove(SPEED_ACCURACY);
    }

    public boolean hasBearing() {
        return has(BEARING);
    }

    public float getBearing() {
        return (float) mOptional[BEARING];
    }

    /** Kept as an angle from 0 up to, but without, 360 degrees. */
    public void setBearing(float degrees) {
        if (Float.isNaN(degrees) || Float.isInfinite(degrees)) throw new IllegalArgumentException("bearing is " + degrees);
        float turn = degrees % 360;
        if (turn < 0) turn += 360;
        put(BEARING, turn == 0 ? 0 : turn);  // no -0
    }

    public void removeBearing() {
        remove(BEARING);
    }

    public boolean hasBearingAccuracy() {
        return has(BEARING_ACCURACY);
    }

    public float getBearingAccuracyDegrees() {
        return (float) mOptional[BEARING_ACCURACY];
    }

    public void setBearingAccuracyDegrees(float degrees) {
        put(BEARING_ACCURACY, degrees);
    }

    public void removeBearingAccuracy() {
        remove(BEARING_ACCURACY);
    }

    public boolean hasMslAltitude() {
        return has(MSL_ALTITUDE);
    }

    public double getMslAltitudeMeters() {
        return mOptional[MSL_ALTITUDE];
    }

    public void setMslAltitudeMeters(double meters) {
        put(MSL_ALTITUDE, meters);
    }

    public void removeMslAltitude() {
        remove(MSL_ALTITUDE);
    }

    public boolean hasMslAltitudeAccuracy() {
        return has(MSL_ALTITUDE_ACCURACY);
    }

    public float getMslAltitudeAccuracyMeters() {
        return (float) mOptional[MSL_ALTITUDE_ACCURACY];
    }

    public void setMslAltitudeAccuracyMeters(float meters) {
        put(MSL_ALTITUDE_ACCURACY, meters);
    }

    public void removeMslAltitudeAccuracy() {
        remove(MSL_ALTITUDE_ACCURACY);
    }

    public boolean isMock() {
        return mMock;
    }

    public void setMock(boolean mock) {
        mMock = mock;
    }

    public boolean isFromMockProvider() {
        return mMock;
    }

    public boolean isComplete() {
        return mProvider != null && hasAccuracy() && mTime != 0 && mElapsedRealtimeNanos != 0;
    }

    public Bundle getExtras() {
        return mExtras;
    }

    public void setExtras(Bundle extras) {
        mExtras = extras == null ? null : new Bundle(extras);
    }

    // --- distances and directions ----------------------------------------------------------

    /** In metres, the shortest way over the ground. */
    public float distanceTo(Location dest) {
        return (float) way(mLatitude, mLongitude, dest.mLatitude, dest.mLongitude)[0];
    }

    /** In degrees east of north, from -180 to 180: where the shortest way begins. */
    public float bearingTo(Location dest) {
        return (float) way(mLatitude, mLongitude, dest.mLatitude, dest.mLongitude)[1];
    }

    /** results: the distance and, if there is room, the direction at the start and at the end. */
    public static void distanceBetween(double startLatitude, double startLongitude, double endLatitude, double endLongitude, float[] results) {
        if (results == null || results.length < 1) throw new IllegalArgumentException("results is null or has length < 1");
        final double[] way = way(startLatitude, startLongitude, endLatitude, endLongitude);
        for (int i = 0; i < Math.min(results.length, way.length); i++) results[i] = (float) way[i];
    }

    /**
     * The inverse formula of T. Vincenty (1975) for the shortest line between two points on the ellipsoid WGS84. It comes nearer to
     * the result in each round. For points that are nearly opposite it may not get there, so it ends after 20 rounds as on Android.
     */
    private static double[] way(double lat1, double lon1, double lat2, double lon2) {
        final double a = 6378137.0, b = 6356752.3142, f = (a - b) / a;
        final double l = Math.toRadians(lon2) - Math.toRadians(lon1);
        final double u1 = Math.atan((1 - f) * Math.tan(Math.toRadians(lat1))), u2 = Math.atan((1 - f) * Math.tan(Math.toRadians(lat2)));
        final double sinU1 = Math.sin(u1), cosU1 = Math.cos(u1), sinU2 = Math.sin(u2), cosU2 = Math.cos(u2);
        double lambda = l, sin = 0, cos = 0, sigma = 0, deltaSigma = 0, scale = 0;
        for (int round = 0; round < 20; round++) {
            sin = Math.sin(lambda);
            cos = Math.cos(lambda);
            final double sinSigma = Math.hypot(cosU2 * sin, cosU1 * sinU2 - sinU1 * cosU2 * cos);
            final double cosSigma = sinU1 * sinU2 + cosU1 * cosU2 * cos;
            sigma = Math.atan2(sinSigma, cosSigma);
            final double sinAlpha = sinSigma == 0 ? 0 : cosU1 * cosU2 * sin / sinSigma;
            final double cosSqAlpha = 1 - sinAlpha * sinAlpha;
            final double cos2Sm = cosSqAlpha == 0 ? 0 : cosSigma - 2 * sinU1 * sinU2 / cosSqAlpha;
            final double square = 2 * cos2Sm * cos2Sm - 1;
            final double uSq = cosSqAlpha * (a * a - b * b) / (b * b);
            scale = 1 + uSq / 16384 * (4096 + uSq * (-768 + uSq * (320 - 175 * uSq)));
            final double bB = uSq / 1024 * (256 + uSq * (-128 + uSq * (74 - 47 * uSq)));
            deltaSigma = bB * sinSigma * (cos2Sm + bB / 4 * (cosSigma * square
                    - bB / 6 * cos2Sm * (4 * sinSigma * sinSigma - 3) * (4 * cos2Sm * cos2Sm - 3)));
            final double c = f / 16 * cosSqAlpha * (4 + f * (4 - 3 * cosSqAlpha));
            final double before = lambda;
            lambda = l + (1 - c) * f * sinAlpha * (sigma + c * sinSigma * (cos2Sm + c * cosSigma * square));
            if (Math.abs((lambda - before) / lambda) < 1.0e-12) break;
        }
        return new double[] {b * scale * (sigma - deltaSigma), Math.toDegrees(Math.atan2(cosU2 * sin, cosU1 * sinU2 - sinU1 * cosU2 * cos)),
                Math.toDegrees(Math.atan2(cosU1 * sin, cosU1 * sinU2 * cos - sinU1 * cosU2))};
    }

    /** "-105.5", "-105:30" or "-105:30:0", with the decimal point of the default language. */
    public static String convert(double coordinate, int outputType) {
        if (!(coordinate >= -180 && coordinate <= 180)) throw new IllegalArgumentException("coordinate=" + coordinate);
        if (outputType < 0 || outputType > 2) throw new IllegalArgumentException(outputType + " is an unrecognized format");
        final StringBuilder out = new StringBuilder(coordinate < 0 ? "-" : "");
        double rest = Math.abs(coordinate);
        for (int i = 0; i < outputType; i++) {
            final int whole = (int) rest;
            out.append(whole).append(':');
            rest = (rest - whole) * 60;
        }
        return out.append(new DecimalFormat("###.#####").format(rest)).toString();
    }

    /** The other way round. */
    public static double convert(String coordinate) {
        final boolean negative = coordinate.startsWith("-");
        final StringTokenizer parts = new StringTokenizer(negative ? coordinate.substring(1) : coordinate, ":");
        final int count = parts.countTokens();
        try {
            if (count == 1) {
                final double value = Double.parseDouble(parts.nextToken());
                return negative ? -value : value;
            }
            if (count > 1) {
                final int degrees = Integer.parseInt(parts.nextToken());
                final double minutes = count == 2 ? Double.parseDouble(parts.nextToken()) : Integer.parseInt(parts.nextToken());
                final double seconds = count == 2 ? 0 : Double.parseDouble(parts.nextToken());
                final boolean last = negative && degrees == 180 && minutes == 0 && seconds == 0;
                if (degrees >= 0 && (degrees < 180 || last) && minutes >= 0 && minutes < 60 && seconds >= 0 && seconds < 60) {
                    final double value = (degrees * 3600.0 + minutes * 60 + seconds) / 3600;
                    return negative ? -value : value;
                }
            }
        } catch (NumberFormatException e) {
            throw new IllegalArgumentException("coordinate=" + coordinate, e);
        }
        throw new IllegalArgumentException("coordinate=" + coordinate);
    }

    @Override
    public boolean equals(Object other) {
        if (this == other) return true;
        if (!(other instanceof Location)) return false;
        final Location o = (Location) other;
        if (mPresent != o.mPresent) return false;
        for (int i = 0; i < OPTIONAL_VALUES; i++) {
            if (has(i) && Double.compare(mOptional[i], o.mOptional[i]) != 0) return false;
        }
        return mTime == o.mTime && mElapsedRealtimeNanos == o.mElapsedRealtimeNanos && Double.compare(mLatitude, o.mLatitude) == 0
                && Double.compare(mLongitude, o.mLongitude) == 0 && Objects.equals(mProvider, o.mProvider) && sameExtras(mExtras, o.mExtras);
    }

    /** No extras are the same as an empty Bundle. */
    private static boolean sameExtras(Bundle a, Bundle b) {
        final boolean none = a == null || a.isEmpty();
        if (none || b == null || b.isEmpty()) return none && (b == null || b.isEmpty());
        if (!a.keySet().equals(b.keySet())) return false;
        for (String key : a.keySet()) {
            if (!Objects.equals(a.get(key), b.get(key))) return false;
        }
        return true;
    }

    @Override
    public int hashCode() {
        return Objects.hash(mProvider, mElapsedRealtimeNanos, mLatitude, mLongitude);
    }

    @Override
    public String toString() {
        final StringBuilder s = new StringBuilder("Location[").append(mProvider);
        s.append(String.format(Locale.ROOT, " %.6f,%.6f", mLatitude, mLongitude));
        if (hasAccuracy()) s.append(" hAcc=").append(getAccuracy());
        s.append(" et=").append(getElapsedRealtimeMillis()).append("ms");
        if (hasAltitude()) s.append(" alt=").append(getAltitude());
        if (hasAltitude() && hasVerticalAccuracy()) s.append(" vAcc=").append(getVerticalAccuracyMeters());
        if (hasMslAltitude()) s.append(" mslAlt=").append(getMslAltitudeMeters());
        if (hasMslAltitude() && hasMslAltitudeAccuracy()) s.append(" mslAltAcc=").append(getMslAltitudeAccuracyMeters());
        if (hasSpeed()) s.append(" vel=").append(getSpeed());
        if (hasSpeed() && hasSpeedAccuracy()) s.append(" sAcc=").append(getSpeedAccuracyMetersPerSecond());
        if (hasBearing()) s.append(" bear=").append(getBearing());
        if (hasBearing() && hasBearingAccuracy()) s.append(" bAcc=").append(getBearingAccuracyDegrees());
        if (mMock) s.append(" mock");
        if (mExtras != null && !mExtras.isEmpty()) s.append(" {").append(mExtras).append('}');
        return s.append(']').toString();
    }

    @Override
    public int describeContents() {
        return 0;
    }

    @Override
    public void writeToParcel(Parcel parcel, int flags) {
        parcel.writeString(mProvider);
        parcel.writeLong(mTime);
        parcel.writeLong(mElapsedRealtimeNanos);
        parcel.writeDouble(mLatitude);
        parcel.writeDouble(mLongitude);
        parcel.writeInt(mMock ? 1 : 0);
        parcel.writeInt(mPresent);
        for (int i = 0; i < OPTIONAL_VALUES; i++) {
            if (has(i)) parcel.writeDouble(mOptional[i]);
        }
        parcel.writeBundle(mExtras);
    }
}
