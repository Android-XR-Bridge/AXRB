package axrb.test.platform;

import static axrb.test.platform.MainActivity.fails;
import static axrb.test.platform.MainActivity.same;

import android.graphics.Matrix;
import android.view.MotionEvent;
import android.view.VelocityTracker;

/** A MotionEvent of several moves. */
final class MotionHistory {
    private MotionHistory() {}

    /** Time and position of all moves, the history's first. */
    private static String moves(MotionEvent e) {
        final StringBuilder b = new StringBuilder();
        for (int i = 0; i < e.getHistorySize(); i++) b.append(e.getHistoricalEventTime(i)).append(':').append(e.getHistoricalX(i)).append(',').append(e.getHistoricalY(0, i)).append(' ');
        return b.append(e.getEventTime()).append(':').append(e.getX()).append(',').append(e.getY()).toString();
    }

    static void run() {
        final MotionEvent e = MotionEvent.obtain(100, 110, MotionEvent.ACTION_MOVE, 1, 2, 0);
        same(moves(e), "110:1.0,2.0");
        fails(IllegalArgumentException.class, () -> e.getHistoricalX(0));
        e.addBatch(120, 3, 4, 1, 0, 0);
        e.addBatch(130, 5, 6, 1, 0, 0);
        same(moves(e), "110:1.0,2.0 120:3.0,4.0 130:5.0,6.0");
        e.offsetLocation(10, 20);
        same(moves(e), "110:11.0,22.0 120:13.0,24.0 130:15.0,26.0");
        same(e.getRawX(), 5f);
        e.addBatch(140, 7, 8, 1, 0, 0);  // where the others are
        same(moves(e), "110:11.0,22.0 120:13.0,24.0 130:15.0,26.0 140:17.0,28.0");
        final MotionEvent copy = MotionEvent.obtain(e), none = MotionEvent.obtainNoHistory(e);
        e.setLocation(0, 0);
        same(moves(e), "110:-6.0,-6.0 120:-4.0,-4.0 130:-2.0,-2.0 140:0.0,0.0");
        same(moves(copy), "110:11.0,22.0 120:13.0,24.0 130:15.0,26.0 140:17.0,28.0");
        same(moves(none), "140:17.0,28.0");
        final Matrix twice = new Matrix();
        twice.setScale(2, 3);
        copy.transform(twice);
        same(moves(copy), "110:22.0,66.0 120:26.0,72.0 130:30.0,78.0 140:34.0,84.0");
        same(copy.getHistoricalAxisValue(MotionEvent.AXIS_Y, 1) + " " + copy.getHistoricalPressure(1), "72.0 1.0");
        final MotionEvent.PointerCoords at = new MotionEvent.PointerCoords();
        copy.getHistoricalPointerCoords(0, 2, at);
        same(at.x + " " + at.y + " " + at.pressure, "30.0 78.0 1.0");
        for (int pos : new int[] {-1, 3}) fails(IllegalArgumentException.class, () -> copy.getHistoricalY(pos));
        fails(IllegalArgumentException.class, () -> copy.getHistoricalY(1, 0));

        // Many, and the speed, which the history belongs to: 2 pixels a millisecond, then as fast back within one event.
        final MotionEvent many = MotionEvent.obtain(0, 0, MotionEvent.ACTION_MOVE, 0, 0, 0);
        for (int i = 1; i <= 1000; i++) many.addBatch(i, i * 2, 0, 1, 0, 0);
        same(many.getHistorySize() + " " + many.getHistoricalX(999) + " " + many.getX(), "1000 1998.0 2000.0");
        final VelocityTracker speed = VelocityTracker.obtain();
        speed.addMovement(MotionEvent.obtain(0, 1000, MotionEvent.ACTION_DOWN, 0, 0, 0));
        speed.addMovement(MotionEvent.obtain(0, 1100, MotionEvent.ACTION_MOVE, 200, 0, 0));
        final MotionEvent back = MotionEvent.obtain(0, 1210, MotionEvent.ACTION_MOVE, 200, 0, 0);
        for (int t = 1220; t <= 1300; t += 10) back.addBatch(t, 200 - (t - 1210) * 2, 0, 1, 0, 0);
        speed.addMovement(back);
        speed.computeCurrentVelocity(1);
        same(Math.round(speed.getXVelocity()), -2);
    }
}
