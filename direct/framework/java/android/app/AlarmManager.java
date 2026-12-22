package android.app;

import android.content.Context;
import android.os.Handler;
import android.os.Looper;
import android.os.Parcel;
import android.os.Parcelable;
import android.os.SystemClock;
import android.os.WorkSource;
import android.util.Log;
import java.util.ArrayList;
import java.util.Timer;
import java.util.TimerTask;

/**
 * Alarms run on a timer while this process is alive; they do not wake the
 * device or restart the app. Wakeup and non-wakeup types behave alike, inexact
 * alarms fire at their nominal time, and a PendingIntent alarm replaces an
 * earlier alarm for the same PendingIntent.
 */
public class AlarmManager {
    private static final String TAG = "AlarmManager";

    public static final int RTC_WAKEUP = 0;
    public static final int RTC = 1;
    public static final int ELAPSED_REALTIME_WAKEUP = 2;
    public static final int ELAPSED_REALTIME = 3;

    public static final long INTERVAL_FIFTEEN_MINUTES = 15 * 60 * 1000;
    public static final long INTERVAL_HALF_HOUR = 2 * INTERVAL_FIFTEEN_MINUTES;
    public static final long INTERVAL_HOUR = 2 * INTERVAL_HALF_HOUR;
    public static final long INTERVAL_HALF_DAY = 12 * INTERVAL_HOUR;
    public static final long INTERVAL_DAY = 2 * INTERVAL_HALF_DAY;

    public static final String ACTION_NEXT_ALARM_CLOCK_CHANGED = "android.app.action.NEXT_ALARM_CLOCK_CHANGED";
    public static final String ACTION_SCHEDULE_EXACT_ALARM_PERMISSION_STATE_CHANGED =
            "android.app.action.SCHEDULE_EXACT_ALARM_PERMISSION_STATE_CHANGED";

    public interface OnAlarmListener {
        void onAlarm();
    }

    public static final class AlarmClockInfo implements Parcelable {
        public static final Parcelable.Creator<AlarmClockInfo> CREATOR = new Parcelable.Creator<AlarmClockInfo>() {
            public AlarmClockInfo createFromParcel(Parcel in) {
                long trigger = in.readLong();
                return new AlarmClockInfo(trigger, PendingIntent.readPendingIntentOrNullFromParcel(in));
            }

            public AlarmClockInfo[] newArray(int size) {
                return new AlarmClockInfo[size];
            }
        };

        private final long mTriggerTime;
        private final PendingIntent mShowIntent;

        public AlarmClockInfo(long triggerTime, PendingIntent showIntent) {
            mTriggerTime = triggerTime;
            mShowIntent = showIntent;
        }

        public long getTriggerTime() {
            return mTriggerTime;
        }

        public PendingIntent getShowIntent() {
            return mShowIntent;
        }

        public int describeContents() {
            return 0;
        }

        public void writeToParcel(Parcel dest, int flags) {
            dest.writeLong(mTriggerTime);
            PendingIntent.writePendingIntentOrNullToParcel(mShowIntent, dest);
        }
    }

    private static final class Alarm extends TimerTask {
        final PendingIntent operation;
        final OnAlarmListener listener;
        final Handler handler;
        final long interval;
        final AlarmClockInfo clock;

        Alarm(PendingIntent operation, OnAlarmListener listener, Handler handler, long interval,
                AlarmClockInfo clock) {
            this.operation = operation;
            this.listener = listener;
            this.handler = handler;
            this.interval = interval;
            this.clock = clock;
        }

        @Override
        public void run() {
            if (interval == 0) remove(this);
            if (operation != null) {
                try {
                    operation.send();
                } catch (PendingIntent.CanceledException e) {
                    Log.w(TAG, "alarm PendingIntent was canceled; dropping the alarm");
                    cancel();
                    remove(this);
                } catch (RuntimeException e) {
                    // An exception would kill the shared timer thread.
                    Log.e(TAG, "alarm " + operation + " failed", e);
                }
            } else {
                handler.post(new Runnable() {
                    public void run() {
                        listener.onAlarm();
                    }
                });
            }
        }
    }

    // Process-wide: one timer thread and one alarm list for all AlarmManager instances.
    private static Timer sTimer;
    private static final ArrayList<Alarm> sAlarms = new ArrayList<Alarm>();

    private final Context mContext;

    public AlarmManager(Context context) {
        mContext = context;
    }

    private static void remove(Alarm a) {
        synchronized (sAlarms) {
            sAlarms.remove(a);
        }
    }

    private static long delayFor(int type, long triggerAtMillis) {
        long now;
        switch (type) {
            case RTC:
            case RTC_WAKEUP:
                now = System.currentTimeMillis();
                break;
            case ELAPSED_REALTIME:
            case ELAPSED_REALTIME_WAKEUP:
                now = SystemClock.elapsedRealtime();
                break;
            default:
                throw new IllegalArgumentException("Invalid alarm type " + type);
        }
        return Math.max(0, triggerAtMillis - now);
    }

    private void schedule(int type, long triggerAtMillis, long interval, PendingIntent operation,
            OnAlarmListener listener, Handler handler, AlarmClockInfo clock) {
        if (operation == null && listener == null) throw new NullPointerException("operation and listener are null");
        long delay = delayFor(type, triggerAtMillis);
        if (listener != null) cancel(listener);
        if (operation != null) cancel(operation);
        Handler h = handler != null ? handler : new Handler(Looper.getMainLooper());
        Alarm a = new Alarm(operation, listener, h, interval, clock);
        synchronized (sAlarms) {
            if (sTimer == null) sTimer = new Timer("AlarmManager", true);
            sAlarms.add(a);
            if (interval > 0) {
                sTimer.scheduleAtFixedRate(a, delay, interval);
            } else {
                sTimer.schedule(a, delay);
            }
        }
    }

    public void set(int type, long triggerAtMillis, PendingIntent operation) {
        schedule(type, triggerAtMillis, 0, operation, null, null, null);
    }

    public void set(int type, long triggerAtMillis, String tag, OnAlarmListener listener, Handler targetHandler) {
        schedule(type, triggerAtMillis, 0, null, listener, targetHandler, null);
    }

    public void set(int type, long triggerAtMillis, long windowMillis, long intervalMillis, PendingIntent operation,
            WorkSource workSource) {
        schedule(type, triggerAtMillis, intervalMillis, operation, null, null, null);
    }

    public void setRepeating(int type, long triggerAtMillis, long intervalMillis, PendingIntent operation) {
        if (intervalMillis <= 0) throw new IllegalArgumentException("interval must be positive");
        // Android 5.1+ raises repeating intervals below one minute to one minute.
        schedule(type, triggerAtMillis, Math.max(intervalMillis, 60 * 1000), operation, null, null, null);
    }

    public void setInexactRepeating(int type, long triggerAtMillis, long intervalMillis, PendingIntent operation) {
        setRepeating(type, triggerAtMillis, intervalMillis, operation);
    }

    public void setWindow(int type, long windowStartMillis, long windowLengthMillis, PendingIntent operation) {
        schedule(type, windowStartMillis, 0, operation, null, null, null);
    }

    public void setWindow(int type, long windowStartMillis, long windowLengthMillis, String tag,
            OnAlarmListener listener, Handler targetHandler) {
        schedule(type, windowStartMillis, 0, null, listener, targetHandler, null);
    }

    public void setExact(int type, long triggerAtMillis, PendingIntent operation) {
        schedule(type, triggerAtMillis, 0, operation, null, null, null);
    }

    public void setExact(int type, long triggerAtMillis, String tag, OnAlarmListener listener,
            Handler targetHandler) {
        schedule(type, triggerAtMillis, 0, null, listener, targetHandler, null);
    }

    public void setAndAllowWhileIdle(int type, long triggerAtMillis, PendingIntent operation) {
        schedule(type, triggerAtMillis, 0, operation, null, null, null);
    }

    public void setExactAndAllowWhileIdle(int type, long triggerAtMillis, PendingIntent operation) {
        schedule(type, triggerAtMillis, 0, operation, null, null, null);
    }

    public void setAlarmClock(AlarmClockInfo info, PendingIntent operation) {
        schedule(RTC_WAKEUP, info.getTriggerTime(), 0, operation, null, null, info);
    }

    public void cancel(PendingIntent operation) {
        if (operation == null) throw new NullPointerException("cancel() called with a null PendingIntent");
        synchronized (sAlarms) {
            for (int i = sAlarms.size() - 1; i >= 0; i--) {
                Alarm a = sAlarms.get(i);
                if (a.operation == operation) {
                    a.cancel();
                    sAlarms.remove(i);
                }
            }
        }
    }

    public void cancel(OnAlarmListener listener) {
        if (listener == null) throw new NullPointerException("cancel() called with a null OnAlarmListener");
        synchronized (sAlarms) {
            for (int i = sAlarms.size() - 1; i >= 0; i--) {
                Alarm a = sAlarms.get(i);
                if (a.listener == listener) {
                    a.cancel();
                    sAlarms.remove(i);
                }
            }
        }
    }

    public AlarmClockInfo getNextAlarmClock() {
        AlarmClockInfo next = null;
        synchronized (sAlarms) {
            for (Alarm a : sAlarms) {
                if (a.clock != null && (next == null || a.clock.getTriggerTime() < next.getTriggerTime())) {
                    next = a.clock;
                }
            }
        }
        return next;
    }

    public boolean canScheduleExactAlarms() {
        return true;
    }

    public void setTime(long millis) {
        throw new SecurityException("setTime: neither user " + android.os.Process.myUid()
                + " nor current process has android.permission.SET_TIME");
    }

    public void setTimeZone(String timeZone) {
        throw new SecurityException("setTimeZone: neither user " + android.os.Process.myUid()
                + " nor current process has android.permission.SET_TIME_ZONE");
    }
}
