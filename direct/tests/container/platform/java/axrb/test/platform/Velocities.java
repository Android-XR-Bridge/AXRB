package axrb.test.platform;

import android.view.MotionEvent;
import android.view.VelocityTracker;

/** VelocityTracker: how fast a finger was when it lifted, with the numbers of Android's "lsq2". */
final class Velocities {
    private Velocities() {}

    static void run() {
        // Time in ms and position of a finger, and its speed in px/s at the end.
        lifts(2000, 0, 0, 10, 20);
        lifts(1000, 0, 0, 10, 10, 20, 20);
        lifts(1500, 0, 0, 10, 0, 20, 10);
        lifts(-500, 0, 0, 10, 10, 20, 10);
        lifts(800, 0, 0, 10, 1, 20, 4, 30, 9, 40, 16);
        lifts(228.57f, 0, 0, 10, 10, 20, 20, 30, 30, 40, 30);
        lifts(-50, 0, 0, 30, 30, 60, 60, 90, 90, 120, 90);
        lifts(0, 0, 5);
        // It stood still for longer than 40 ms on the way: only what came after that counts.
        lifts(1000, 0, 0, 10, 90, 60, 100, 70, 110);
        lifts(0, 0, 0, 10, 90, 60, 100);
        // Two positions at the same time: the later one counts.
        lifts(2000, 0, 0, 10, 5, 10, 20);
    }

    private static void lifts(float speed, int... way) {
        final int last = way.length - 2;
        for (int wait : new int[] {1, 8, 41, 90, 500}) {
            final VelocityTracker tracker = VelocityTracker.obtain();
            for (int i = 0; i <= last; i += 2) add(tracker, way[i], i == 0 ? MotionEvent.ACTION_DOWN : MotionEvent.ACTION_MOVE, way[i + 1]);
            // The same position once more: soon it changes nothing, later the finger had stopped before it lifted.
            add(tracker, way[last] + wait, MotionEvent.ACTION_UP, way[last + 1]);
            near(tracker, 1000, Float.MAX_VALUE, wait > 40 ? 0 : speed);
            near(tracker, 1, Float.MAX_VALUE, wait > 40 ? 0 : speed / 1000);
            near(tracker, 1000, 600, wait > 40 ? 0 : Math.max(-600, Math.min(600, speed)));
            tracker.recycle();
        }
    }

    private static void add(VelocityTracker tracker, int time, int action, int at) {
        final MotionEvent event = MotionEvent.obtain(1000, 1000 + time, action, at, -2 * at, 0);
        tracker.addMovement(event);
        event.recycle();
    }

    private static void near(VelocityTracker tracker, int units, float max, float want) {
        tracker.computeCurrentVelocity(units, max);
        final float x = tracker.getXVelocity(), y = tracker.getYVelocity(), down = Math.max(-max, Math.min(max, -2 * want));
        if (Math.abs(x - want) > 0.1f || max == Float.MAX_VALUE && Math.abs(y - down) > 0.2f)
            throw new AssertionError("got " + x + ", " + y + ", want " + want + ", " + down);
    }
}
