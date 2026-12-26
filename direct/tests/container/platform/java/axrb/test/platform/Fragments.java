package axrb.test.platform;

import static axrb.test.platform.MainActivity.fails;
import static axrb.test.platform.MainActivity.same;

import android.app.Activity;
import android.app.Dialog;
import android.app.DialogFragment;
import android.app.Fragment;
import android.app.FragmentManager;
import android.content.Context;
import android.content.Intent;
import android.os.Bundle;
import android.util.AttributeSet;
import android.view.InflateException;
import android.view.LayoutInflater;
import android.view.View;
import android.view.ViewGroup;
import android.widget.TextView;
import java.util.concurrent.CompletableFuture;
import java.util.concurrent.TimeUnit;

/** Fragments with views: out of the activity's layout, in containers and in a dialog. The orders are Android's. */
public class Fragments extends Activity {
    private static final StringBuilder sEvents = new StringBuilder();
    private static CompletableFuture<Void> sDone;

    static void run(Activity from) throws Exception {
        // The first one of an activity that has been running for a while.
        final CompletableFuture<Void> late = new CompletableFuture<>();
        from.runOnUiThread(() -> {
            final Fragment part = new Part();
            from.getFragmentManager().beginTransaction().add(part, "late").commitNow();
            from.getFragmentManager().beginTransaction().remove(part).commitNow();
            late.complete(null);
        });
        late.get(8, TimeUnit.SECONDS);
        events("late.attach late.create late.view:null late.made late.created late.restored late.start late.resume "
                + "late.pause late.stop late.viewGone late.destroy late.detach");

        sDone = new CompletableFuture<>();
        from.startActivity(new Intent(from, Fragments.class));
        sDone.get(8, TimeUnit.SECONDS);
    }

    private static void event(Object what) {
        sEvents.append(what).append(' ');
    }

    private static void events(String want) {
        final String got = sEvents.toString().trim();
        sEvents.setLength(0);
        same(got, want);
    }

    private void step(MainActivity.Test test) {
        try {
            test.run();
        } catch (Throwable e) {
            sDone.completeExceptionally(e);
        }
    }

    @Override
    protected void onCreate(Bundle state) {
        super.onCreate(state);
        step(() -> {
            setContentView(R.layout.fragments);
            events("header.inflate header.attach header.create header.view:null header.made "
                    + "named.inflate named.attach named.create named.view:null named.made");
            final Fragment header = getFragmentManager().findFragmentById(R.id.header);
            same(getFragmentManager().findFragmentByTag("top"), header);
            same(header.getView(), findViewById(R.id.header));
            same(header.getView().getTag(), "top");
            same(header.getView().getLayoutParams().height, 30);
            same(((ViewGroup) header.getView().getParent()).indexOfChild(header.getView()), 0);
            same(header.isInLayout() && header.isAdded(), true);
            same(header.getId(), R.id.header);
            final Fragment named = getFragmentManager().findFragmentById(R.id.named);
            same(named.getView().getParent(), findViewById(R.id.named));

            getFragmentManager().beginTransaction().add(R.id.holder, new Part(), "a").commit();
            same(getFragmentManager().findFragmentByTag("a"), null);
        });
    }

    @Override
    protected void onStart() {
        super.onStart();
        step(() -> {
            events("header.created header.restored named.created named.restored "
                    + "a.attach a.create a.view:FrameLayout a.made a.created a.restored");
            final View view = getFragmentManager().findFragmentByTag("a").getView();
            same(view.getParent(), findViewById(R.id.holder));
            same(view.getLayoutParams().height, 7);
        });
    }

    @Override
    protected void onPostResume() {
        super.onPostResume();
        findViewById(R.id.holder).post(() -> {
            step(this::running);
            finish();
        });
    }

    private void running() {
        events("header.start named.start a.start header.resume named.resume a.resume");
        final FragmentManager manager = getFragmentManager();
        final ViewGroup holder = findViewById(R.id.holder);
        final Fragment a = manager.findFragmentByTag("a");
        same(a.isVisible() && a.isResumed() && !a.isInLayout(), true);
        same(a.getText(R.string.app).toString() + a.getString(R.string.with, 3), "Platform3 times");

        // Two in a row before the first has run: the second still finds what the first put there.
        manager.beginTransaction().replace(R.id.holder, new Part(), "b").commit();
        manager.beginTransaction().replace(R.id.holder, new Part()).commit();
        same(manager.executePendingTransactions(), true);
        events("a.pause a.stop a.viewGone a.destroy a.detach b.attach b.create b.view:FrameLayout b.made b.created b.restored b.start b.resume "
                + "b.pause b.stop b.viewGone b.destroy b.detach holder.attach holder.create holder.view:FrameLayout holder.made holder.created "
                + "holder.restored holder.start holder.resume");
        final Fragment last = manager.findFragmentById(R.id.holder);
        same(holder.getChildCount(), 1);
        same(holder.getChildAt(0), last.getView());
        same(a.getView(), null);

        manager.beginTransaction().hide(last).commitNow();
        same(last.getView().getVisibility() + " " + last.isHidden() + last.isVisible(), View.GONE + " truefalse");
        manager.beginTransaction().show(last).commitNow();
        same(last.getView().getVisibility() + " " + last.isHidden() + last.isVisible(), View.VISIBLE + " falsetrue");
        manager.beginTransaction().remove(last).commitNow();
        same(holder.getChildCount(), 0);
        events("holder.hidden:true holder.hidden:false holder.pause holder.stop holder.viewGone holder.destroy holder.detach");

        // One without a view, as libraries use for permissions.
        final Fragment plain = new Fragment();
        manager.beginTransaction().add(plain, "plain").commitNow();
        same(plain.isAdded() + " " + plain.isVisible() + " " + plain.getView(), "true false null");

        fails(InflateException.class, () -> getLayoutInflater().inflate(R.layout.nameless, null));
        fails(InflateException.class, () -> getLayoutInflater().inflate(R.layout.fragments, null)); // the ids are taken
        fails(IllegalArgumentException.class, () -> manager.beginTransaction().add(R.id.plain, new Fragment()).commitNow());
        sEvents.setLength(0);
        dialog(manager);
    }

    private void dialog(FragmentManager manager) {
        final Question question = new Question();
        question.show(manager, "question");
        manager.executePendingTransactions();
        events("dialog view made");
        same(question.getDialog().isShowing(), true);
        same(question.getDialog().findViewById(R.id.plain), question.getView());
        question.dismiss();
        manager.executePendingTransactions();
        events("viewGone");
        same(question.getDialog(), null);

        // In a container it is a fragment like any other.
        final Question inside = new Question();
        manager.beginTransaction().add(R.id.holder, inside).commitNow();
        events("view made");
        same(inside.getShowsDialog() + " " + inside.getDialog(), "false null");
        same(inside.getView().getParent(), findViewById(R.id.holder));
    }

    @Override
    protected void onDestroy() {
        super.onDestroy();
        sDone.complete(null);
    }

    public static class Part extends Fragment {
        private void event(String what) {
            Fragments.event((getTag() == null ? getResourceName() : getTag().equals("top") ? "header" : getTag()) + "." + what);
        }

        private String getResourceName() {
            return getActivity() == null ? "holder" : getResources().getResourceEntryName(getId());
        }

        @Override
        public void onInflate(Context context, AttributeSet attrs, Bundle state) {
            super.onInflate(context, attrs, state);
            event("inflate");
        }

        @Override
        public void onAttach(Context context) {
            super.onAttach(context);
            event("attach");
        }

        @Override
        public void onCreate(Bundle state) {
            super.onCreate(state);
            event("create");
        }

        @Override
        public View onCreateView(LayoutInflater inflater, ViewGroup container, Bundle state) {
            event("view:" + (container == null ? null : container.getClass().getSimpleName()));
            return inflater.inflate(R.layout.part, container, false);
        }

        @Override
        public void onViewCreated(View view, Bundle state) {
            event("made");
        }

        @Override
        public void onActivityCreated(Bundle state) {
            super.onActivityCreated(state);
            event("created");
        }

        @Override
        public void onViewStateRestored(Bundle state) {
            super.onViewStateRestored(state);
            event("restored");
        }

        @Override
        public void onStart() {
            super.onStart();
            event("start");
        }

        @Override
        public void onResume() {
            super.onResume();
            event("resume");
        }

        @Override
        public void onPause() {
            super.onPause();
            event("pause");
        }

        @Override
        public void onStop() {
            super.onStop();
            event("stop");
        }

        @Override
        public void onDestroyView() {
            super.onDestroyView();
            event("viewGone");
        }

        @Override
        public void onDestroy() {
            super.onDestroy();
            event("destroy");
        }

        @Override
        public void onDetach() {
            super.onDetach();
            event("detach");
        }

        @Override
        public void onHiddenChanged(boolean hidden) {
            event("hidden:" + hidden);
        }
    }

    public static class Question extends DialogFragment {
        @Override
        public Dialog onCreateDialog(Bundle state) {
            event("dialog");
            return new Dialog(getActivity());
        }

        @Override
        public View onCreateView(LayoutInflater inflater, ViewGroup container, Bundle state) {
            event("view");
            final TextView view = new TextView(inflater.getContext());
            view.setId(R.id.plain);
            return view;
        }

        @Override
        public void onViewCreated(View view, Bundle state) {
            event("made");
        }

        @Override
        public void onDestroyView() {
            super.onDestroyView();
            event("viewGone");
        }
    }
}
