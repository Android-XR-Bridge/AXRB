package axrb.test.typing;

import android.app.Activity;
import android.app.AlertDialog;
import android.app.Dialog;
import android.content.Context;
import android.content.pm.PackageManager;
import android.os.Bundle;
import android.os.Handler;
import android.os.Looper;
import android.text.InputType;
import android.util.Log;
import android.view.inputmethod.EditorInfo;
import android.view.inputmethod.InputMethodManager;
import android.widget.EditText;
import java.util.Arrays;

/** Asks for a line of text as game engines on a headset do: a dialog with a text field and the soft keyboard. */
public class MainActivity extends Activity {
    static void report(String name, Object value) {
        Log.i("XrTest", "RESULT " + name + "=" + value);
    }

    @Override
    protected void onCreate(Bundle state) {
        super.onCreate(state);
        report("permission", getPackageManager().checkPermission("android.permission.RECORD_AUDIO", getPackageName())
                == PackageManager.PERMISSION_GRANTED);
        final Handler handler = new Handler(Looper.getMainLooper());
        final Object token = new Object();
        handler.postDelayed(() -> report("cancelled", false), token, 10);
        handler.removeCallbacksAndMessages(token);
        ask("text", InputType.TYPE_CLASS_TEXT, () -> ask("number", InputType.TYPE_CLASS_NUMBER, this::choose));
    }

    /** Dialogs without a text field: a message, a list to tick, and one that is only read. */
    private void choose() {
        new AlertDialog.Builder(this).setTitle("Storage").setMessage("Allow access?").setCancelable(false)
                .setPositiveButton("Allow", (d, which) -> {
                    report("allowed", which + " " + hasWindowFocus());
                    tick();
                })
                .setNegativeButton("Deny", (d, which) -> report("allowed", which)).show();
    }

    private void tick() {
        final boolean[] ticked = {true, false, false};
        new AlertDialog.Builder(this).setMultiChoiceItems(new String[] {"a", "b", "c"}, ticked, null)
                .setPositiveButton("OK", (d, which) -> report("ticked", Arrays.toString(ticked)))
                .setOnDismissListener(d -> {
                    report("dismissed", true);
                    finish();
                }).show();
    }

    private void ask(String name, int type, Runnable next) {
        final Dialog dialog = new Dialog(this);
        final EditText field = new EditText(this);
        final InputMethodManager input = (InputMethodManager) getSystemService(Context.INPUT_METHOD_SERVICE);
        field.setSingleLine(true);
        field.setInputType(type);
        field.setImeOptions(EditorInfo.IME_ACTION_DONE);
        field.setText("1");
        field.setOnEditorActionListener((view, action, event) -> {
            report(name, action + " " + field.getText());
            report(name + "_hidden", input.hideSoftInputFromWindow(field.getWindowToken(), 0));
            dialog.dismiss();
            next.run();
            return true;
        });
        dialog.setContentView(field);
        dialog.setOnShowListener(d -> {
            field.requestFocus();
            report(name + "_shown", input.showSoftInput(field, 0));
        });
        dialog.setOnCancelListener(d -> {
            report(name + "_cancelled", field.getText());
            finish();
        });
        dialog.show();
    }
}
