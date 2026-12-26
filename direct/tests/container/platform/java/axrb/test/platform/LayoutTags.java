package axrb.test.platform;

import static axrb.test.platform.MainActivity.fails;
import static axrb.test.platform.MainActivity.same;

import android.app.Activity;
import android.content.Context;
import android.util.AttributeSet;
import android.view.ContextThemeWrapper;
import android.view.InflateException;
import android.view.LayoutInflater;
import android.view.View;
import android.view.ViewGroup;
import android.widget.FrameLayout;
import android.widget.TextView;
import java.util.ArrayList;
import java.util.Arrays;

/** An activity is asked for the tags of its layouts: this is how the fragments of AndroidX get into them. */
final class LayoutTags {
    private static final ArrayList<String> sAsked = new ArrayList<>();

    private LayoutTags() {}

    /** What MainActivity answers for a tag. */
    static View create(View parent, String name, Context context, AttributeSet attrs) {
        sAsked.add((parent == null ? "" : parent.getClass().getSimpleName() + "/") + name);
        return name.equals("axrb.test.Container") ? new FrameLayout(context, attrs) : null;
    }

    static void asked(Activity activity) {
        inflate(LayoutInflater.from(activity));
        same(sAsked, Arrays.asList("LinearLayout", "LinearLayout/axrb.test.Container", "LinearLayout/TextView"));
        same(activity.getLayoutInflater(), LayoutInflater.from(activity));

        // A theme of its own around the activity, as every dialog has.
        inflate(LayoutInflater.from(new ContextThemeWrapper(activity, android.R.style.Theme_DeviceDefault)));
        same(sAsked.size(), 3);

        // The application's own factory comes first; the activity gets what it leaves.
        final LayoutInflater own = activity.getLayoutInflater().cloneInContext(activity);
        own.setFactory2(new LayoutInflater.Factory2() {
            @Override
            public View onCreateView(View parent, String name, Context context, AttributeSet attrs) {
                return name.equals("TextView") ? new TextView(context, attrs) : null;
            }

            @Override
            public View onCreateView(String name, Context context, AttributeSet attrs) {
                throw new AssertionError("the form without the parent is for a Factory");
            }
        });
        inflate(own);
        same(sAsked, Arrays.asList("LinearLayout", "LinearLayout/axrb.test.Container"));

        // The application's context has no activity to ask.
        sAsked.clear();
        fails(InflateException.class, () -> LayoutInflater.from(activity.getApplicationContext()).inflate(R.layout.tags, null));
        same(sAsked.size(), 0);
    }

    private static void inflate(LayoutInflater inflater) {
        sAsked.clear();
        final ViewGroup root = (ViewGroup) inflater.inflate(R.layout.tags, null);
        same(root.getChildCount(), 2);
        final View made = root.findViewById(R.id.container);
        same(made.getClass(), FrameLayout.class);
        same(made.getLayoutParams().width + " " + made.getLayoutParams().height, "10 20");
        same(root.findViewById(R.id.plain).getClass(), TextView.class);
    }
}
