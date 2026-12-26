package android.app;

import android.content.Context;
import android.content.res.TypedArray;
import android.util.AttributeSet;
import android.view.View;
import java.util.ArrayList;
import java.util.List;

public class FragmentManager {
    final Activity mActivity;
    final ArrayList<Fragment> mAdded = new ArrayList<Fragment>();
    /** How far fragments are brought up now: only once the activity's onCreate is over do they get their views. */
    private int mState = Fragment.CREATED;

    FragmentManager(Activity activity) {
        mActivity = activity;
    }

    public FragmentTransaction beginTransaction() {
        return new FragmentTransaction(this);
    }

    public Fragment findFragmentByTag(String tag) {
        if (tag == null) return null;
        for (int i = mAdded.size() - 1; i >= 0; i--) {
            Fragment f = mAdded.get(i);
            if (tag.equals(f.mTag)) return f;
        }
        return null;
    }

    public Fragment findFragmentById(int id) {
        for (int i = mAdded.size() - 1; i >= 0; i--) {
            Fragment f = mAdded.get(i);
            if (f.mFragmentId == id) return f;
        }
        return null;
    }

    public List<Fragment> getFragments() {
        return new ArrayList<Fragment>(mAdded);
    }

    // Committed transactions not run yet (they run on the main thread's next
    // turn, or now through executePendingTransactions).
    private final ArrayList<FragmentTransaction> mPending = new ArrayList<FragmentTransaction>();

    void enqueue(FragmentTransaction t) {
        synchronized (mPending) {
            mPending.add(t);
        }
        new android.os.Handler(android.os.Looper.getMainLooper()).post(new Runnable() {
            public void run() {
                if (!isDestroyed()) executePendingTransactions();
            }
        });
    }

    public boolean executePendingTransactions() {
        boolean ran = false;
        for (;;) {
            FragmentTransaction t;
            synchronized (mPending) {
                if (mPending.isEmpty()) return ran;
                t = mPending.remove(0);
            }
            t.execute();
            ran = true;
        }
    }

    public boolean isDestroyed() {
        return mActivity.isDestroyed();
    }

    void addFragment(Fragment f) {
        f.mFragmentManager = this;
        f.mActivity = mActivity;
        f.mAdded = true;
        f.mRemoving = false;
        mAdded.add(f);
        f.moveUpTo(mState);
    }

    private static final int[] TAG_ATTRS = {android.R.attr.name, android.R.attr.id, android.R.attr.tag};

    /** The view of a layout's &lt;fragment&gt; tag, which makes the fragment that the tag names. */
    View onCreateView(View parent, Context context, AttributeSet attrs) {
        final TypedArray a = context.obtainStyledAttributes(attrs, TAG_ATTRS);
        String name = attrs.getAttributeValue(null, "class");
        if (name == null) name = a.getString(0);
        final int id = a.getResourceId(1, View.NO_ID);
        final String tag = a.getString(2);
        a.recycle();

        final int container = parent != null ? parent.getId() : 0;
        if (container == View.NO_ID && id == View.NO_ID && tag == null) {
            throw new IllegalArgumentException(attrs.getPositionDescription()
                    + ": Must specify unique android:id, android:tag, or have a parent with an id for " + name);
        }
        Fragment same = id != View.NO_ID ? findFragmentById(id) : null;
        if (same == null) same = findFragmentByTag(tag);
        if (same == null && container != View.NO_ID && container != 0) same = findFragmentById(container);
        if (same != null) {
            throw new IllegalArgumentException(attrs.getPositionDescription() + ": Duplicate id 0x"
                    + Integer.toHexString(id) + ", tag " + tag + ", or parent id 0x" + Integer.toHexString(container)
                    + " with another fragment for " + name);
        }
        final Fragment f = Fragment.instantiate(context, name, null);
        f.mFromLayout = true;
        f.mFragmentId = id != View.NO_ID ? id : container;
        f.mContainerId = container;
        f.mTag = tag;
        f.mActivity = mActivity;
        f.onInflate((Context) mActivity, attrs, null);
        addFragment(f);
        if (f.mView == null) throw new IllegalStateException("Fragment " + name + " did not create a view.");
        if (id != View.NO_ID) f.mView.setId(id);
        if (f.mView.getTag() == null) f.mView.setTag(tag);
        return f.mView;
    }

    private void moveUpTo(int state) {
        mState = state;
        for (Fragment f : getFragments()) f.moveUpTo(state);
        executePendingTransactions();
    }

    void dispatchActivityCreated() {
        moveUpTo(Fragment.ACTIVITY_CREATED);
    }

    void dispatchStart() {
        moveUpTo(Fragment.STARTED);
    }

    void dispatchResume() {
        moveUpTo(Fragment.RESUMED);
    }

    void dispatchPause() {
        mState = Fragment.STARTED;
        for (Fragment f : getFragments()) f.performPause();
    }

    void dispatchStop() {
        mState = Fragment.ACTIVITY_CREATED;
        for (Fragment f : getFragments()) f.performStop();
    }

    void dispatchDestroy() {
        for (Fragment f : getFragments()) {
            f.performRemove();
        }
        mAdded.clear();
    }

    void dispatchRequestPermissionsResult(int requestCode, String[] permissions, int[] grantResults) {
        for (Fragment f : getFragments()) f.onRequestPermissionsResult(requestCode, permissions, grantResults);
    }
}
