package com.axrb.runtime;

import android.app.Dialog;
import android.util.LongSparseArray;
import android.view.View;
import android.view.ViewGroup;
import android.widget.CompoundButton;
import android.widget.TextView;
import java.util.ArrayList;
import java.util.List;

/**
 * A dialog of an app that has no window on the desktop (a headset's), asked in
 * a window of the host's: the texts of its views, and a button for each view
 * that can be clicked. The answer is a click on that view. A dialog that is
 * still there after it (a box was ticked) is asked again. Main thread.
 */
public final class DesktopQuestion {
    private static final LongSparseArray<DesktopQuestion> sOpen = new LongSparseArray<>();
    private static long sNext;

    private final Dialog mDialog;
    private final boolean mCancelable;
    private final List<View> mAnswers = new ArrayList<>();
    private long mId;

    private DesktopQuestion(Dialog dialog, boolean cancelable) {
        mDialog = dialog;
        mCancelable = cancelable;
    }

    /** Null for a dialog that says nothing and has nothing to answer. */
    public static DesktopQuestion ask(Dialog dialog, boolean cancelable) {
        final DesktopQuestion question = new DesktopQuestion(dialog, cancelable);
        return question.show() ? question : null;
    }

    private boolean show() {
        final List<String> texts = new ArrayList<>(), labels = new ArrayList<>();
        mAnswers.clear();
        collect(mDialog.getWindow().getDecorView(), texts, labels);
        if (labels.isEmpty() && (texts.isEmpty() || !mCancelable)) return false;
        String title = "";
        // The first of several texts is the heading, where it is one line.
        if (texts.size() > 1 && texts.get(0).length() <= 80 && texts.get(0).indexOf('\n') < 0) title = texts.remove(0);
        final CharSequence app = mDialog.getContext().getApplicationInfo()
                .loadLabel(mDialog.getContext().getPackageManager());
        mId = ++sNext;
        sOpen.put(mId, this);
        nativeAsk(mId, String.valueOf(app), title, String.join("\n\n", texts), labels.toArray(new String[0]),
                mCancelable);
        return true;
    }

    public void close() {
        if (mId == 0) return;
        sOpen.remove(mId);
        nativeClose(mId);
        mId = 0;
    }

    private void collect(View view, List<String> texts, List<String> labels) {
        if (view.getVisibility() != View.VISIBLE) return;
        if (view.hasOnClickListeners() || view instanceof CompoundButton) {
            if (!view.isEnabled()) return;
            final List<String> inside = new ArrayList<>();
            texts(view, inside);
            String label = inside.isEmpty() ? "" : String.join(" ", inside);
            // A clickable area without a name of its own around other views.
            if (view instanceof ViewGroup && (label.isEmpty() || hasAnswer((ViewGroup) view))) {
                collectChildren((ViewGroup) view, texts, labels);
                return;
            }
            if (label.isEmpty()) label = "Button " + (labels.size() + 1);
            if (view instanceof CompoundButton) label = (((CompoundButton) view).isChecked() ? "\u2611 " : "\u2610 ") + label;
            mAnswers.add(view);
            labels.add(label);
        } else if (view instanceof ViewGroup) {
            collectChildren((ViewGroup) view, texts, labels);
        } else {
            texts(view, texts);
        }
    }

    private void collectChildren(ViewGroup group, List<String> texts, List<String> labels) {
        for (int i = 0; i < group.getChildCount(); i++) collect(group.getChildAt(i), texts, labels);
    }

    private static boolean hasAnswer(ViewGroup group) {
        for (int i = 0; i < group.getChildCount(); i++) {
            final View child = group.getChildAt(i);
            if (child.hasOnClickListeners() || child instanceof CompoundButton) return true;
            if (child instanceof ViewGroup && hasAnswer((ViewGroup) child)) return true;
        }
        return false;
    }

    private static void texts(View view, List<String> out) {
        if (view.getVisibility() != View.VISIBLE) return;
        CharSequence text = view instanceof TextView ? ((TextView) view).getText() : null;
        if (text == null || text.length() == 0) text = view.getContentDescription();
        if (text != null && !text.toString().trim().isEmpty()) {
            out.add(text.toString().trim());
        } else if (view instanceof ViewGroup) {
            final ViewGroup group = (ViewGroup) view;
            for (int i = 0; i < group.getChildCount(); i++) texts(group.getChildAt(i), out);
        }
    }

    /** From the host's event loop. */
    static void answered(long id, int index) {
        final DesktopQuestion question = sOpen.get(id);
        if (question == null) return;  // dismissed meanwhile
        sOpen.remove(id);
        question.mId = 0;
        if (index >= 0 && index < question.mAnswers.size()) question.mAnswers.get(index).performClick();
        else question.mDialog.onBackPressed();
        if (question.mId == 0 && question.mDialog.isShowing()) {
            // Buttons that dismiss through a message have their turn first.
            new android.os.Handler(android.os.Looper.getMainLooper()).post(() -> {
                if (question.mId == 0 && question.mDialog.isShowing()) question.show();
            });
        }
    }

    private static native void nativeAsk(long id, String caption, String title, String text, String[] answers,
            boolean cancelable);

    private static native void nativeClose(long id);
}
