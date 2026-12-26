package android.util;

/** Writes to the log. */
public class LogPrinter implements Printer {
    private final int mPriority;
    private final String mTag;

    /** With a priority of {@link Log}, such as Log.INFO. */
    public LogPrinter(int priority, String tag) {
        mPriority = priority;
        mTag = tag;
    }

    @Override
    public void println(String x) {
        Log.println(mPriority, mTag, x);
    }
}
