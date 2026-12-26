package android.app;

import android.os.Handler;
import android.os.Looper;
import java.util.ArrayList;

public class FragmentTransaction {
    private final FragmentManager mManager;
    private final ArrayList<Runnable> mOps = new ArrayList<Runnable>();
    private boolean mCommitted;

    FragmentTransaction(FragmentManager manager) {
        mManager = manager;
    }

    public FragmentTransaction add(Fragment fragment, String tag) {
        return add(0, fragment, tag);
    }

    public FragmentTransaction add(int containerViewId, Fragment fragment) {
        return add(containerViewId, fragment, null);
    }

    public FragmentTransaction add(final int containerViewId, final Fragment fragment, final String tag) {
        mOps.add(new Runnable() {
            public void run() {
                if (mManager.mAdded.contains(fragment)) return;
                fragment.mTag = tag;
                fragment.mFragmentId = fragment.mContainerId = containerViewId;
                mManager.addFragment(fragment);
            }
        });
        return this;
    }

    public FragmentTransaction replace(int containerViewId, Fragment fragment) {
        return replace(containerViewId, fragment, null);
    }

    public FragmentTransaction replace(final int containerViewId, final Fragment fragment, String tag) {
        mOps.add(new Runnable() {
            public void run() {
                // Those that are there when it is this transaction's turn, not when it was put together.
                for (Fragment old : mManager.getFragments()) {
                    if (old != fragment && old.mContainerId == containerViewId) removeNow(old);
                }
            }
        });
        return add(containerViewId, fragment, tag);
    }

    private void removeNow(Fragment fragment) {
        if (mManager.mAdded.remove(fragment)) fragment.performRemove();
    }

    public FragmentTransaction remove(final Fragment fragment) {
        mOps.add(new Runnable() {
            public void run() {
                removeNow(fragment);
            }
        });
        return this;
    }

    public FragmentTransaction hide(final Fragment fragment) {
        return setHidden(fragment, true);
    }

    public FragmentTransaction show(final Fragment fragment) {
        return setHidden(fragment, false);
    }

    private FragmentTransaction setHidden(final Fragment fragment, final boolean hidden) {
        mOps.add(new Runnable() {
            public void run() {
                fragment.setHidden(hidden);
            }
        });
        return this;
    }

    public FragmentTransaction detach(Fragment fragment) {
        return this;
    }

    public FragmentTransaction attach(Fragment fragment) {
        return this;
    }

    public FragmentTransaction addToBackStack(String name) {
        return this;
    }

    public FragmentTransaction setTransition(int transit) {
        return this;
    }

    void execute() {
        for (Runnable op : mOps) op.run();
    }

    public int commit() {
        if (mCommitted) throw new IllegalStateException("commit already called");
        mCommitted = true;
        mManager.enqueue(this);
        return 0;
    }

    public int commitAllowingStateLoss() {
        return commit();
    }

    public void commitNow() {
        mCommitted = true;
        execute();
    }

    public void commitNowAllowingStateLoss() {
        commitNow();
    }
}
