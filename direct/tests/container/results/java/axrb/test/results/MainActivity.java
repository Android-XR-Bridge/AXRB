package axrb.test.results;

import android.app.Activity;
import android.content.Intent;
import android.os.Bundle;
import android.os.Handler;
import android.os.Looper;
import android.util.Log;

/**
 * Activities A, B and C that start each other for a result, and are made again
 * while others are above them. Each plan begins and ends with A alone, and tells
 * the calls that came meanwhile in their order.
 */
public class MainActivity extends Activity {
    public static class Second extends MainActivity {}

    public static class Third extends MainActivity {}

    private static final Class<?>[] KINDS = {MainActivity.class, Second.class, Third.class};

    /** A name, then the steps: the front one opens the next or closes, or one is made again. What "&" joins happens at once. */
    private static final String[] PLANS = {
        "below, open, again A, close",
        "middle, open, open, again B, close, close",
        "both, open, open, again A, again B, close, close",
        "both_twice, open, open, again B, again A, again B, again A, close, close",
        "front, open, again B, close",
        "before_it_starts, again A & open, close",
        "while_it_starts, open & again A, close",
        "while_it_ends, open, open, again B & close, close",
        "after_it_ends, open, open, close & again B, close",
    };

    private static final Handler handler = new Handler(Looper.getMainLooper());
    private static final MainActivity[] pages = new MainActivity[3];
    private static final StringBuilder calls = new StringBuilder();
    private static int plan, step = 1;

    private final int place = java.util.Arrays.asList(KINDS).indexOf(getClass());

    private void tell(String what) {
        calls.append(calls.length() == 0 ? "" : " ").append((char) ('A' + place)).append('.').append(what);
    }

    private static MainActivity front() {
        return pages[2] != null ? pages[2] : pages[1] != null ? pages[1] : pages[0];
    }

    private static void next() {
        final String[] steps = PLANS[plan].split(", ");
        if (step == 1) calls.setLength(0);
        if (step == steps.length) {
            Log.i("Test", "RESULT " + steps[0] + "=" + calls);
            step = 1;
            if (++plan == PLANS.length) {
                pages[0].finish();
                return;
            }
        } else {
            for (String action : steps[step++].split(" & ")) {
                final MainActivity front = front();
                if (action.equals("open")) {
                    front.startActivityForResult(new Intent(front, KINDS[front.place + 1]), front.place + 1);
                } else if (action.equals("close")) {
                    front.setResult(10 + front.place);
                    front.finish();
                } else {
                    pages[action.charAt(6) - 'A'].recreate();
                }
            }
        }
        handler.postDelayed(MainActivity::next, 50);
    }

    @Override
    protected void onCreate(Bundle state) {
        super.onCreate(state);
        final boolean first = pages[0] == null;
        pages[place] = this;
        if (first) {
            handler.postDelayed(MainActivity::next, 50);
            return;
        }
        tell("onCreate" + (getCallingActivity() == null ? "" : " for " + getCallingActivity().getShortClassName()));
    }

    @Override
    protected void onSaveInstanceState(Bundle state) {
        super.onSaveInstanceState(state);
        state.putInt("place", place);
    }

    @Override
    protected void onRestoreInstanceState(Bundle state) {
        super.onRestoreInstanceState(state);
        tell("onRestoreInstanceState" + (state.getInt("place", -1) == place ? "" : " of another"));
    }

    @Override
    protected void onActivityResult(int request, int result, Intent data) {
        tell("onActivityResult " + request + "/" + result);
    }

    @Override
    protected void onResume() {
        super.onResume();
        tell("onResume");
    }

    @Override
    protected void onDestroy() {
        super.onDestroy();
        tell("onDestroy");
        if (isFinishing()) pages[place] = null;
    }
}
