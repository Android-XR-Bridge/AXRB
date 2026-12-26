package axrb.test.platform;

import static axrb.test.platform.MainActivity.same;

import android.app.Activity;
import android.util.TypedValue;
import android.view.Gravity;
import android.view.KeyEvent;
import android.view.View;
import android.widget.EditText;
import java.util.concurrent.FutureTask;

/** The keys that move the cursor in an EditText by lines, pages and to the ends. */
final class EditKeys {
    private static final int HOME = KeyEvent.KEYCODE_MOVE_HOME, END = KeyEvent.KEYCODE_MOVE_END, UP = KeyEvent.KEYCODE_PAGE_UP, DOWN = KeyEvent.KEYCODE_PAGE_DOWN;
    private static final int SHIFT = KeyEvent.META_SHIFT_ON | KeyEvent.META_SHIFT_LEFT_ON, CTRL = KeyEvent.META_CTRL_ON | KeyEvent.META_CTRL_LEFT_ON;
    private static final int ALT = KeyEvent.META_ALT_ON | KeyEvent.META_ALT_LEFT_ON;

    private final EditText edit;

    private EditKeys(Activity activity, String text, boolean single, int width, int lines) {
        edit = new EditText(activity);
        edit.setSingleLine(single);
        edit.setTextSize(TypedValue.COMPLEX_UNIT_PX, 20);
        edit.setPadding(0, 0, 0, 0);
        edit.setGravity(Gravity.TOP);
        edit.setText(text);
        final int height = lines * edit.getLineHeight();
        edit.measure(View.MeasureSpec.makeMeasureSpec(width, View.MeasureSpec.EXACTLY), View.MeasureSpec.makeMeasureSpec(height, View.MeasureSpec.EXACTLY));
        edit.layout(0, 0, width, height);
    }

    /** Where the selection is after each of the keys, from `cursor` on. */
    private String after(int cursor, int meta, int... keys) {
        edit.setSelection(cursor);
        final StringBuilder b = new StringBuilder();
        for (int key : keys) {
            edit.dispatchKeyEvent(new KeyEvent(0, 0, KeyEvent.ACTION_DOWN, key, 0, meta));
            edit.dispatchKeyEvent(new KeyEvent(0, 0, KeyEvent.ACTION_UP, key, 0, meta));
            b.append(b.length() > 0 ? " " : "").append(edit.getSelectionStart());
            if (edit.getSelectionStart() != edit.getSelectionEnd()) b.append('-').append(edit.getSelectionEnd());
        }
        return b.toString();
    }

    static void run(Activity activity) throws Exception {
        final FutureTask<Void> task = new FutureTask<>(() -> {
            all(activity);
            return null;
        });
        activity.runOnUiThread(task);
        task.get();
    }

    private static void all(Activity activity) {
        final String[] texts = {"hello world", "\u05e9\u05dc\u05d5\u05dd \u05e2\u05d5\u05dc\u05dd", "emoji \ud83d\ude00\ud83d\ude00", " "};
        for (String text : texts) {
            for (boolean single : new boolean[] {true, false}) {
                final EditKeys one = new EditKeys(activity, text, single, 500, 3);
                final int n = text.length(), mid = n / 2;
                same(text + one.after(mid, 0, END, END, HOME, HOME, END), text + n + " " + n + " 0 0 " + n);
                same(text + one.after(mid, CTRL, END, HOME), text + n + " 0");
                same(text + one.after(mid, 0, DOWN, UP), text + n + " 0");
                same(text + one.after(n, SHIFT, HOME, END), text + n + "-0 " + n);
                same(text + one.after(0, SHIFT | CTRL, END, HOME), text + "0-" + n + " 0");
                one.edit.setSelection(0, n);
                one.edit.dispatchKeyEvent(new KeyEvent(KeyEvent.ACTION_DOWN, END));
                same(one.edit.getSelectionStart() + " " + one.edit.getSelectionEnd(), n + " " + n);
            }
        }
        for (boolean single : new boolean[] {true, false}) {
            for (int meta : new int[] {0, SHIFT, CTRL, SHIFT | CTRL, ALT}) same(new EditKeys(activity, "", single, 500, 3).after(0, meta, END, HOME, DOWN, UP), "0 0 0 0");
        }

        // Lines of its own; the second is empty.
        final EditKeys lines = new EditKeys(activity, "first\n\nthird line\nlast", false, 500, 4);
        same(lines.after(2, 0, END, HOME), "5 0");
        same(lines.after(6, 0, END, HOME), "6 6");
        same(lines.after(9, 0, END, HOME), "17 7");
        same(lines.after(20, 0, HOME, END), "18 22");
        same(lines.after(9, SHIFT, END, HOME), "9-17 9-7");
        same(lines.after(9, CTRL, END, HOME), "22 0");
        same(lines.after(9, SHIFT | CTRL, HOME, END), "9-0 9-22");

        // Lines that the width makes: at a space, and inside of a long word.
        final EditKeys words = new EditKeys(activity, "wwwwwwww iiii wwwwwwww", false, 160, 9);
        same(words.after(1, 0, END), "" + (words.end(0) - 1));
        same(words.after(words.end(0), 0, HOME, END), words.end(0) + " " + words.edit.length());
        final EditKeys word = new EditKeys(activity, "wwwwwwwwwwwwwwwwwwwwwwwwwwwwwwwwwwwwwwww", false, 160, 9);
        same(word.end(0) > 3 && word.end(0) < 20, true);
        same(word.after(0, 0, END, END, HOME), (word.end(0) - 1) + " " + (word.end(0) - 1) + " 0");  // stays on its line
        same(word.edit.getOffsetForPosition(1000, 1), word.end(0) - 1);

        // Pages of three lines.
        final StringBuilder b = new StringBuilder();
        for (int i = 0; i < 10; i++) b.append("abc\n");
        final EditKeys pages = new EditKeys(activity, b + "abc", false, 500, 3);
        same(pages.after(1, 0, DOWN, DOWN, DOWN, DOWN, DOWN, UP, UP), "13 25 37 43 43 31 19");
        same(pages.after(13, 0, UP, UP), "1 0");
        same(pages.after(13, SHIFT, DOWN, UP, UP), "13-25 13 13-1");
        same(pages.after(13, ALT, DOWN, UP), "43 0");
        same(pages.after(13, CTRL, DOWN, UP), "13 13");
    }

    /** Where the line after `line` starts. */
    private int end(int line) {
        final int y = line * edit.getLineHeight() + edit.getLineHeight() * 3 / 2;
        return edit.getOffsetForPosition(0, y);
    }
}
