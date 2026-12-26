package axrb.test.platform;

import static axrb.test.platform.MainActivity.fails;
import static axrb.test.platform.MainActivity.same;

import android.content.Intent;
import android.location.Location;
import android.os.Bundle;
import android.os.Parcel;
import android.os.SystemClock;

/** A Location has to keep what the app puts into it, in copies and in a Parcel too. */
final class Places {
    private Places() {}

    static void run() {
        final Location empty = new Location("mine");
        same(present(empty), "");
        same(empty.getAccuracy() + " " + empty.getAltitude() + " " + empty.getSpeed() + " " + empty.getBearing() + " " + empty.getExtras(), "0.0 0.0 0.0 0.0 null");

        final Location all = new Location("mine");
        all.setLatitude(52.5163);
        all.setLongitude(-13.3777);
        all.setTime(1234567890123L);
        all.setElapsedRealtimeNanos(5_000_000_123L);
        all.setElapsedRealtimeUncertaintyNanos(1.25);
        all.setAccuracy(3.3f);
        all.setAltitude(34.7);
        all.setVerticalAccuracyMeters(1.1f);
        all.setSpeed(2.2f);
        all.setSpeedAccuracyMetersPerSecond(0.1f);
        all.setBearing(-90);
        all.setBearingAccuracyDegrees(5.5f);
        final Bundle extras = new Bundle();
        extras.putInt("satellites", 7);
        all.setExtras(extras);
        extras.putInt("satellites", 8);  // it has a copy
        final String values = "mine 52.5163 -13.3777 1234567890123 5000000123 1.25 3.3 34.7 1.1 2.2 0.1 270.0 5.5 7";
        final String everything = "uncertainty accuracy altitude vertical speed speedAccuracy bearing bearingAccuracy ";
        same(values(all), values);
        same(present(all), everything);

        final Location copy = new Location(all);
        same(copy, all);
        same(copy.hashCode(), all.hashCode());
        final Location sent = sent(all);
        same(sent, all);
        same(values(sent), values);
        same(present(sent), everything);
        final Location set = new Location("other");
        same(set.equals(all), false);
        set.set(all);
        same(set, all);

        // Taking one value away changes neither the others nor the copies.
        copy.removeSpeed();
        copy.removeAccuracy();
        same(present(copy), "uncertainty altitude vertical speedAccuracy bearing bearingAccuracy ");
        same(copy.equals(all), false);
        same(present(sent(copy)), present(copy));
        same(sent(copy).getSpeed(), 0f);
        same(present(all), everything);
        copy.getExtras().putInt("satellites", 9);
        same(all.getExtras().getInt("satellites"), 7);
        copy.setProvider("other");
        same(copy.getProvider(), "other");
        copy.reset();
        same(copy, new Location((String) null));
        same(present(copy), "");

        // The bearing is an angle from 0 to 360.
        final float[][] turns = {{0, 0}, {Float.intBitsToFloat(0x80000000), 0}, {360, 0}, {-360, 0}, {725, 5}, {-1, 359}, {359.5f, 359.5f}};
        for (float[] turn : turns) {
            empty.setBearing(turn[0]);
            same(empty.getBearing(), turn[1]);
        }
        fails(IllegalArgumentException.class, () -> empty.setBearing(Float.NaN));

        // As the extra of an intent, the way a service tells an activity about it.
        final Parcel p = Parcel.obtain();
        new Intent("place").putExtra("location", all).writeToParcel(p, 0);
        p.setDataPosition(0);
        final Intent back = Intent.CREATOR.createFromParcel(p);
        p.recycle();
        same(back.getParcelableExtra("location"), all);
        same(new Location((Location) back.getParcelableExtra("location")).toString(), all.toString());
        same(all.toString().startsWith("Location[mine 52.516300,-13.377700 hAcc=3.3 et="), true);
        all.setElapsedRealtimeNanos(SystemClock.elapsedRealtimeNanos());
        same(android.os.Build.VERSION.SDK_INT < 33 || Math.abs(all.getElapsedRealtimeAgeMillis()) < 5000, true);
    }

    private static Location sent(Location location) {
        final Parcel p = Parcel.obtain();
        p.writeParcelable(location, 0);
        p.writeInt(4321);
        p.setDataPosition(0);
        final Location back = p.readParcelable(Location.class.getClassLoader());
        same(p.readInt(), 4321);
        p.recycle();
        return back;
    }

    private static String values(Location l) {
        return l.getProvider() + " " + l.getLatitude() + " " + l.getLongitude() + " " + l.getTime() + " " + l.getElapsedRealtimeNanos() + " "
                + l.getElapsedRealtimeUncertaintyNanos() + " " + l.getAccuracy() + " " + l.getAltitude() + " " + l.getVerticalAccuracyMeters() + " " + l.getSpeed() + " "
                + l.getSpeedAccuracyMetersPerSecond() + " " + l.getBearing() + " " + l.getBearingAccuracyDegrees() + " " + l.getExtras().getInt("satellites");
    }

    private static String present(Location l) {
        return (l.hasElapsedRealtimeUncertaintyNanos() ? "uncertainty " : "") + (l.hasAccuracy() ? "accuracy " : "") + (l.hasAltitude() ? "altitude " : "")
                + (l.hasVerticalAccuracy() ? "vertical " : "") + (l.hasSpeed() ? "speed " : "") + (l.hasSpeedAccuracy() ? "speedAccuracy " : "")
                + (l.hasBearing() ? "bearing " : "") + (l.hasBearingAccuracy() ? "bearingAccuracy " : "");
    }
}
