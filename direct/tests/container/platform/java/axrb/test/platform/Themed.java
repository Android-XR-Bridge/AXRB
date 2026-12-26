package axrb.test.platform;

import static axrb.test.platform.MainActivity.same;

import android.app.Activity;
import android.app.AlertDialog;
import android.app.Dialog;
import android.content.Context;
import android.content.res.Resources;
import android.view.ContextThemeWrapper;
import android.view.LayoutInflater;
import android.view.View;

/** Contexts with a theme of their own: every dialog has one, and libraries make them for parts of a layout. */
final class Themed {
    private Themed() {}

    static void contexts(Activity activity) {
        final Context both = new ContextThemeWrapper(activity, R.style.Both);
        same(paddings(both), "1 2");
        same(LayoutInflater.from(both).getContext(), both);
        same(LayoutInflater.from(both), LayoutInflater.from(both));
        same(LayoutInflater.from(activity).getContext(), activity);

        // A second theme goes on top of the first, in the same object.
        final StringBuilder applied = new StringBuilder();
        final ContextThemeWrapper two = new ContextThemeWrapper(activity, R.style.Both) {
            @Override
            protected void onApplyThemeResource(Resources.Theme theme, int resid, boolean first) {
                super.onApplyThemeResource(theme, resid, first);
                applied.append(getResources().getResourceEntryName(resid)).append(first).append(' ');
            }
        };
        final Resources.Theme theme = two.getTheme();
        two.setTheme(R.style.Upper);
        same(paddings(two), "3 2");
        two.setTheme(R.style.Both);
        same(paddings(two), "1 2");
        same(two.getTheme(), theme);
        same(applied.toString(), "Bothtrue Upperfalse Bothfalse ");

        // A theme as such.
        final Resources.Theme made = activity.getResources().newTheme();
        made.applyStyle(R.style.Both, true);
        final ContextThemeWrapper given = new ContextThemeWrapper(activity, made);
        same(given.getTheme(), made);
        same(given.getBaseContext(), activity);
        same(paddings(given), "1 2");
        two.setTheme(R.style.Upper);
        two.setTheme(made);
        same(paddings(two), "1 2");

        final Dialog dialog = new Dialog(activity, R.style.Both);
        same(dialog.getLayoutInflater().getContext(), dialog.getContext());
        dialog.setContentView(R.layout.themed);
        final AlertDialog.Builder builder = new AlertDialog.Builder(activity, R.style.Both);
        same(paddings(builder.getContext()), "1 2");
        same(builder.create().getContext(), builder.getContext());
    }

    private static String paddings(Context context) {
        final View view = LayoutInflater.from(context).inflate(R.layout.themed, null);
        same(view.getContext(), context);
        return view.getPaddingLeft() + " " + view.getPaddingRight();
    }
}
