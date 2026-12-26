package axrb.test.platform;

import static axrb.test.platform.MainActivity.same;

import android.content.ClipData;
import android.content.ClipDescription;
import android.content.ComponentName;
import android.content.Context;
import android.content.Intent;
import android.content.res.Configuration;
import android.graphics.Insets;
import android.graphics.Point;
import android.graphics.PointF;
import android.graphics.Rect;
import android.graphics.RectF;
import android.net.Uri;
import android.os.Bundle;
import android.os.LocaleList;
import android.os.Parcel;
import android.os.Parcelable;
import android.os.Process;
import android.os.UserHandle;
import android.util.SizeF;
import java.util.ArrayList;
import java.util.Arrays;
import java.util.Locale;

/** Values of the framework that apps put into the state they save and into intents: each has to come back from a Parcel. */
final class ParcelValues {
    private ParcelValues() {}

    static void run(Context context) {
        final Configuration configuration = new Configuration(context.getResources().getConfiguration());
        configuration.fontScale = 1.3f;
        configuration.densityDpi = 321;
        configuration.setLocale(new Locale("de", "AT"));
        final Parcelable[] values = {
                new Rect(1, -2, 3, 4), new RectF(1.5f, -2, 3, 4), new Point(5, -6), new PointF(5.5f, -6), Insets.of(1, 2, 3, 4), Insets.NONE, new SizeF(1.5f, 2),
                new ComponentName("some.app", "some.app.Main"), configuration, new LocaleList(Locale.GERMANY, Locale.FRENCH), new LocaleList(),
        };
        final ArrayList<String> failed = new ArrayList<>();
        for (Parcelable value : values) {
            try {
                final Parcelable back = sent(value);
                if (!value.equals(back) || back.getClass() != value.getClass() || back == value && value != Insets.NONE) failed.add(value + " is " + back);
            } catch (Throwable e) {
                failed.add(value.getClass().getSimpleName() + ": " + e);
            }
        }
        same(failed, new ArrayList<String>());
        same(((Configuration) sent(configuration)).locale, configuration.locale);

        // As a saved state: together, in lists, and not changed by what the app does afterwards.
        final Bundle state = new Bundle();
        final Rect bounds = new Rect(1, 2, 3, 4);
        state.putParcelable("bounds", bounds);
        state.putParcelableArrayList("path", new ArrayList<>(Arrays.asList(new PointF(1, 2), null, new PointF(3, 4))));
        state.putParcelable("last", new Point(9, 9));
        final Parcel p = Parcel.obtain();
        p.writeBundle(state);
        bounds.set(0, 0, 0, 0);
        p.setDataPosition(0);
        final Bundle read = p.readBundle();
        same(read.getParcelable("bounds"), new Rect(1, 2, 3, 4));
        same(read.getParcelableArrayList("path"), Arrays.asList(new PointF(1, 2), null, new PointF(3, 4)));
        same(read.getParcelable("last"), new Point(9, 9));

        // The forms with a null, and the user.
        final Parcel names = Parcel.obtain();
        ComponentName.writeToParcel(new ComponentName("a", "b"), names);
        ComponentName.writeToParcel(null, names);
        UserHandle.writeToParcel(Process.myUserHandle(), names);
        UserHandle.writeToParcel(null, names);
        names.writeParcelable(Process.myUserHandle(), 0);
        names.setDataPosition(0);
        same(ComponentName.readFromParcel(names), new ComponentName("a", "b"));
        same(ComponentName.readFromParcel(names), null);
        same(UserHandle.readFromParcel(names), Process.myUserHandle());
        same(UserHandle.readFromParcel(names), null);
        same(names.readParcelable(null), Process.myUserHandle());

        final ClipData clip = new ClipData("label", new String[] {ClipDescription.MIMETYPE_TEXT_PLAIN, ClipDescription.MIMETYPE_TEXT_HTML},
                new ClipData.Item("text", "<b>text</b>"));
        clip.addItem(new ClipData.Item(null, new Intent("some.action").putExtra("n", 3), Uri.parse("content://some/thing")));
        final ClipData back = sent(clip);
        same(back.toString(), clip.toString());
        same(back.getItemAt(0).getHtmlText() + back.getItemAt(1).getUri() + back.getItemAt(1).getIntent().getIntExtra("n", 0), "<b>text</b>content://some/thing3");
        same(back.getDescription().getMimeType(1) + back.getDescription().getLabel(), "text/htmllabel");
    }

    private static <T extends Parcelable> T sent(T value) {
        final Parcel p = Parcel.obtain();
        p.writeParcelable(value, 0);
        p.writeInt(42);
        p.setDataPosition(0);
        final T back = p.readParcelable(null);
        same(p.readInt(), 42);
        p.recycle();
        return back;
    }
}
