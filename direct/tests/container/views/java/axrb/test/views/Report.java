package axrb.test.views;

import android.util.Log;

/** What the test's Python side reads from the log: "RESULT name=value". */
final class Report {
    private Report() {}

    static void result(String name, Object value) {
        Log.i("ContainerTest", "RESULT " + name + "=" + value);
    }
}
