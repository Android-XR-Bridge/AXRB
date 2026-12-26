package axrb.test.views;

import android.content.Context;
import android.graphics.Bitmap;
import android.graphics.Canvas;
import android.text.TextPaint;
import android.util.TypedValue;
import android.view.KeyEvent;
import android.view.View;
import android.widget.EditText;
import android.widget.TextView;
import java.util.ArrayList;
import java.util.List;

/** Where TextView breaks its lines, and that a part of a text looks the same as the whole; "ok" or what is wrong. */
final class TextLayout {
    /** Texts whose characters are not as wide alone, or at the end of a line, as they are in the whole text. */
    private static final String[] TEXTS = {
        "The quick brown fox AVAVA To Ty We. office fl fi \u201cYo\u201d \u2014 T. V\u2019s L\u2019Avenir",
        "\u0627\u0644\u0633\u0644\u0627\u0645 \u0639\u0644\u064a\u0643\u0645 \u0633\u0633\u0633\u0633\u0633\u0633 \u0644\u0627 \u0625\u0644\u0647 123 (a)",
        "\u0915\u094d\u0937\u0924\u094d\u0930\u093f\u092f \u0938\u094d\u0924\u094d\u0930\u0940 \u0939\u093f\u0928\u094d\u0926\u0940 \u0930\u094d\u0915\u093f",
        "\u0e01\u0e33\u0e25\u0e31\u0e07\u0e17\u0e33\u0e07\u0e32\u0e19\u0e19\u0e49\u0e33\u0e1b\u0e48\u0e32",
        "\u65e5\u672c\u8a9e\u306e\u30c6\u30ad\u30b9\u30c8\u3001\u6298\u308a\u8fd4\u3057\u3002\ud55c\uad6d\uc5b4 \u4e2d\u6587",
        "\ud83d\ude00\ud83d\udc4d\ud83c\udffd a \ud83d\udc68\u200d\ud83d\udc69\u200d\ud83d\udc67\u200d\ud83d\udc66\ud83c\udde9\ud83c\uddea 1\ufe0f\u20e3 b",
        "e\u0301a\u0308o\u0302\u0301 Z\u0351\u036b\u0343\u036a q\u0307\u0323", "a\tbb\tccc\t\tdddd x\teeeee\tf",
        "word   word      word    ", "Donaudampfschifffahrtsgesellschaft_https://example.org/a?b=c", "", " ", "line one\r and\r",
    };

    private TextLayout() {}

    /** Every text at several sizes and widths, down to less than a character. */
    static String lines(Context context) {
        final TextView view = new TextView(context);
        for (int look = 0; look < 4; look++) {
            view.setTextSize(TypedValue.COMPLEX_UNIT_PX, look == 3 ? 33.5f : 14);
            view.setTypeface(look == 2 ? android.graphics.Typeface.SERIF : null, look);
            view.getPaint().setLetterSpacing(look == 1 ? 0.1f : 0);
            for (String text : TEXTS) {
                for (int width : new int[] {3, 17, 40, 95, 230}) {
                    view.setText(text + "\n" + text + " " + text + "\r\n\n" + text);
                    final String wrong = check(view, width);
                    if (wrong != null) return "look " + look + ", " + wrong;
                }
            }
        }
        return "ok";
    }

    /** An editor's lines after each of some edits, and after its width has changed. */
    static String typing(Context context) {
        final EditText edit = new EditText(context);
        edit.setPadding(0, 0, 0, 0);
        edit.setText(TEXTS[0] + "\n" + TEXTS[1] + "\n\n" + TEXTS[0] + "\n" + TEXTS[5]);
        final int[] keys = {KeyEvent.KEYCODE_A, KeyEvent.KEYCODE_SPACE, KeyEvent.KEYCODE_ENTER, KeyEvent.KEYCODE_V,
                KeyEvent.KEYCODE_DEL, KeyEvent.KEYCODE_DEL, KeyEvent.KEYCODE_FORWARD_DEL};
        for (int step = 0; step < 40; step++) {
            final int width = step % 10 < 8 ? 150 : 80;
            edit.setSelection(step * 7 % (edit.length() + 1));
            final int key = keys[step % keys.length];
            edit.onKeyDown(key, new KeyEvent(KeyEvent.ACTION_DOWN, key));
            if (step % 9 == 0) edit.append("\n" + TEXTS[step % TEXTS.length]);
            final String wrong = check(edit, width);
            if (wrong != null) return "step " + step + ", " + wrong;
        }
        return "ok";
    }

    /** A long text drawn in strips, as a scroll view shows it, against the whole. */
    static String strips(Context context) {
        final TextView view = new TextView(context);
        view.setText(String.join("\n", TEXTS));
        check(view, 120);
        final Bitmap whole = Bitmap.createBitmap(120, view.getHeight(), Bitmap.Config.ARGB_8888);
        view.draw(new Canvas(whole));
        final int height = 23;
        int inked = 0;
        for (int top = 0; top + height <= whole.getHeight(); top += height) {
            final Bitmap strip = Bitmap.createBitmap(120, height, Bitmap.Config.ARGB_8888);
            final Canvas canvas = new Canvas(strip);
            canvas.translate(0, -top);
            view.draw(canvas);
            for (int y = 0; y < height; y++) {
                for (int x = 0; x < 120; x++) {
                    final int alpha = strip.getPixel(x, y) >>> 24;
                    final int expected = whole.getPixel(x, top + y) >>> 24;
                    if (Math.abs(alpha - expected) > 8) return "differs at " + x + "," + (top + y);
                    if (alpha != 0) inked++;
                }
            }
        }
        return inked > 1000 ? "ok" : "hardly any text: " + inked;
    }

    /** Lays the view out and compares where its lines start with expected(); null if they are the same. */
    private static String check(TextView view, int width) {
        view.measure(View.MeasureSpec.makeMeasureSpec(width, View.MeasureSpec.EXACTLY),
                View.MeasureSpec.makeMeasureSpec(0, View.MeasureSpec.UNSPECIFIED));
        view.layout(0, 0, view.getMeasuredWidth(), view.getMeasuredHeight());
        final List<Integer> starts = new ArrayList<Integer>();
        for (int line = 0; line < view.getLineCount(); line++) {
            starts.add(view.getOffsetForPosition(-1000, (line + 0.5f) * view.getLineHeight()));
        }
        final List<Integer> expected = expected(view.getText().toString(), width, view.getPaint());
        if (starts.equals(expected)) return null;
        return "width " + width + ": " + starts + ", expected " + expected + " of " + view.getText();
    }

    /** A line has as many characters as measure no more than the width, and ends after its last space if it has one. */
    private static List<Integer> expected(String text, int width, TextPaint paint) {
        final List<Integer> starts = new ArrayList<Integer>();
        int start = 0;
        for (String paragraph : text.split("\n", -1)) {
            final int length = paragraph.length();
            int line = 0;
            if (paint.measureText(paragraph) <= width) {
                starts.add(start);
                line = length;
            }
            while (line < length) {
                starts.add(start + line);
                int end = line;
                while (end < length && paint.measureText(paragraph, line, end + 1) <= width) end++;
                if (end == length) break;
                final int space = paragraph.lastIndexOf(' ', end - 1);
                line = space >= line ? space + 1 : Math.max(end, line + 1);
                while (line < length && paragraph.charAt(line) == ' ') line++;
            }
            start += length + 1;
        }
        return starts;
    }
}
