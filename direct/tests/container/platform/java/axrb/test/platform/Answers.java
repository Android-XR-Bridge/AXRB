package axrb.test.platform;

import static axrb.test.platform.MainActivity.same;

import android.app.Activity;
import android.app.Application;
import android.app.Dialog;
import android.app.Fragment;
import android.app.Notification;
import android.app.Service;
import android.content.Intent;
import android.content.pm.ApplicationInfo;
import android.content.pm.PackageInfo;
import android.media.AudioRecord;
import android.media.AudioTrack;
import android.media.MediaPlayer;
import android.media.MediaRecorder;
import android.net.Uri;
import android.os.Bundle;
import android.telephony.CellSignalStrengthLte;
import android.view.KeyEvent;
import android.view.MotionEvent;
import android.view.Surface;
import android.view.View;
import android.view.accessibility.AccessibilityEvent;
import android.webkit.WebView;
import android.widget.ArrayAdapter;
import android.widget.Button;
import android.widget.EditText;
import android.widget.FrameLayout;
import android.widget.Spinner;
import android.widget.TextView;
import java.lang.reflect.Method;
import java.lang.reflect.Modifier;
import java.util.ArrayList;

/** Every method of a class that can be made has to have a body: without one the app that calls it ends with an AbstractMethodError. */
final class Answers {
    private Answers() {}

    static void run(Activity activity) {
        final Class<?>[] classes = {
                Activity.class, Application.class, Dialog.class, Fragment.class, Service.class, View.class, FrameLayout.class, TextView.class, EditText.class, Button.class, Spinner.class,
                WebView.class, ArrayAdapter.class, Notification.class, PackageInfo.class, ApplicationInfo.class, Intent.class, Uri.class, Bundle.class, KeyEvent.class, MotionEvent.class,
                Surface.class, AudioTrack.class, AudioRecord.class, MediaPlayer.class, MediaRecorder.class, CellSignalStrengthLte.class,
        };
        final ArrayList<String> without = new ArrayList<>();
        for (Class<?> c : classes) {
            if (Modifier.isAbstract(c.getModifiers())) continue;
            for (Method m : c.getMethods()) if (Modifier.isAbstract(m.getModifiers())) without.add(c.getSimpleName() + "." + m.getName());
        }
        same(without, new ArrayList<String>());

        // What the overriding methods of an app call with super.
        same(activity.onCreateView("tag", activity, null), null);
        same(activity.onCreateView(null, "tag", activity, null), null);
        activity.onCreateContextMenu(null, null, null);
        new Dialog(activity).onCreateContextMenu(null, null, null);
        final Fragment fragment = new Fragment();
        fragment.onLowMemory();
        fragment.onConfigurationChanged(activity.getResources().getConfiguration());
        new View(activity).sendAccessibilityEventUnchecked(AccessibilityEvent.obtain(AccessibilityEvent.TYPE_VIEW_CLICKED));
        same(new TextView(activity).onPreDraw(), true);  // false would mean: do not draw
        same(new KeyEvent(KeyEvent.ACTION_DOWN, KeyEvent.KEYCODE_A).describeContents(), 0);
    }
}
