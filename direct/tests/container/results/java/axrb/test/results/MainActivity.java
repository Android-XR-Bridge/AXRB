package axrb.test.results;

import android.app.Activity;
import android.content.Intent;
import android.os.Bundle;
import android.os.Handler;
import android.os.Looper;
import android.util.AndroidRuntimeException;
import android.util.Log;

/**
 * Activities A, B and C that start each other for a result, are made again while
 * others are above them, and end below others. Each plan begins and ends with A
 * alone, and tells the calls that came meanwhile in their order.
 */
public class MainActivity extends Activity {
    public static class Second extends MainActivity {}

    public static class Third extends MainActivity {}

    private static final Class<?>[] KINDS = {MainActivity.class, Second.class, Third.class};

    /**
     * A name, then the steps. The front one opens the next for a result, goes on to it without, forwards to it (it shall
     * answer instead) or closes; A asks C; one is made again or ends. What "&" joins happens at once.
     */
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
        "goes_on, open, go & end B, close",
        "ends_later, open, go, end B, close",
        "made_again_meanwhile, open, go & end B, again A, close",
        "two, open & ask C, end B, close",
        "two_from_the_top, open & ask C, close, close",
        "asker_ends, open, open, end B, close",
        "asker_ends_at_once, open, open, close & end B",
        "forwards, open, forward & end B, close",
        "forwards_and_stays, open, forward, close, close",
        "ends_and_forwards, open, end B & forward, close",
        "forwards_and_asks, open, forward for a result, close",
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

    /** The one that an action names at its end. */
    private static MainActivity page(String action) {
        return pages[action.charAt(action.length() - 1) - 'A'];
    }

    private Intent to(int place) {
        return new Intent(this, KINDS[place]);
    }

    private static void next() {
        final String[] steps = PLANS[plan].split(", ");
        if (step == 1) calls.setLength(0);
        if (step == steps.length) {
            Log.i("Test", "RESULT " + steps[0] + "=" + calls);
            step = 1;
            if (++plan == PLANS.length) {
                for (MainActivity page : pages) if (page != null) page.finish();
                return;
            }
        } else {
            for (String action : steps[step++].split(" & ")) {
                final MainActivity front = front();
                if (action.equals("open")) {
                    front.startActivityForResult(front.to(front.place + 1), front.place + 1);
                } else if (action.equals("ask C")) {
                    pages[0].startActivityForResult(front.to(2), 2);
                } else if (action.equals("go")) {
                    front.startActivity(front.to(front.place + 1));
                } else if (action.equals("forward")) {
                    front.startActivity(front.to(front.place + 1).addFlags(Intent.FLAG_ACTIVITY_FORWARD_RESULT));
                } else if (action.equals("forward for a result")) {
                    try {
                        front.startActivityForResult(front.to(front.place + 1).addFlags(Intent.FLAG_ACTIVITY_FORWARD_RESULT), 5);
                    } catch (AndroidRuntimeException e) {
                        front.tell("refused");
                    }
                } else if (action.startsWith("again")) {
                    page(action).recreate();
                } else {
                    final MainActivity ending = action.equals("close") ? front : page(action);
                    ending.setResult(10 + ending.place);
                    ending.finish();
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
