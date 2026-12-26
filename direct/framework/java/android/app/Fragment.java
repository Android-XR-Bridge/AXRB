package android.app;

import android.content.Context;
import android.content.Intent;
import android.content.pm.PackageManager;
import android.os.Bundle;
import android.util.AttributeSet;
import android.view.LayoutInflater;
import android.view.View;
import android.view.ViewGroup;

/**
 * A part of an activity with a life of its own: without a view (what applications
 * attach for permission requests and retained state), or with one, out of a
 * layout's &lt;fragment&gt; or put into a container by a FragmentTransaction.
 * There is no back stack, there are no fragments in fragments, and a recreated
 * activity does not get its fragments back.
 */
public class Fragment {
    /** How far a fragment has come up; each step includes the ones before it. */
    static final int NONE = 0;
    static final int CREATED = 1;
    static final int ACTIVITY_CREATED = 2;
    static final int STARTED = 3;
    static final int RESUMED = 4;

    int mState = NONE;
    Activity mActivity;
    FragmentManager mFragmentManager;
    String mTag;
    int mFragmentId;
    int mContainerId;
    ViewGroup mContainer;
    View mView;
    boolean mFromLayout;
    boolean mHidden;
    boolean mAdded;
    boolean mRemoving;
    boolean mCalled;
    private Bundle mArguments;
    private boolean mRetainInstance;

    public Fragment() {}

    public static Fragment instantiate(Context context, String fname, Bundle args) {
        try {
            Fragment f = (Fragment) context.getClassLoader().loadClass(fname).newInstance();
            if (args != null) f.setArguments(args);
            return f;
        } catch (Exception e) {
            throw new RuntimeException("Unable to instantiate fragment " + fname, e);
        }
    }

    public final Activity getActivity() {
        return mActivity;
    }

    public Context getContext() {
        return mActivity;
    }

    public final FragmentManager getFragmentManager() {
        return mFragmentManager;
    }

    public final String getTag() {
        return mTag;
    }

    public final int getId() {
        return mFragmentId;
    }

    public View getView() {
        return mView;
    }

    public final boolean isInLayout() {
        return mFromLayout;
    }

    public final boolean isHidden() {
        return mHidden;
    }

    public final boolean isAdded() {
        return mActivity != null && mAdded;
    }

    public final boolean isRemoving() {
        return mRemoving;
    }

    public final boolean isResumed() {
        return mState >= RESUMED;
    }

    public final boolean isDetached() {
        return false;
    }

    public final boolean isVisible() {
        return isAdded() && !mHidden && mView != null && mView.getWindowToken() != null
                && mView.getVisibility() == View.VISIBLE;
    }

    public void setArguments(Bundle args) {
        mArguments = args;
    }

    public final Bundle getArguments() {
        return mArguments;
    }

    public void setRetainInstance(boolean retain) {
        mRetainInstance = retain;
    }

    public final boolean getRetainInstance() {
        return mRetainInstance;
    }

    public final android.content.res.Resources getResources() {
        return mActivity.getResources();
    }

    public final String getString(int resId) {
        return mActivity.getString(resId);
    }

    public final String getString(int resId, Object... formatArgs) {
        return mActivity.getString(resId, formatArgs);
    }

    public final CharSequence getText(int resId) {
        return mActivity.getText(resId);
    }

    /** The inflater that onCreateView gets. */
    public LayoutInflater onGetLayoutInflater(Bundle savedInstanceState) {
        if (mActivity == null) {
            throw new IllegalStateException("onGetLayoutInflater() cannot be executed until the Fragment is attached");
        }
        return mActivity.getLayoutInflater();
    }

    public final LayoutInflater getLayoutInflater() {
        return onGetLayoutInflater(null);
    }

    /** For a fragment out of a layout, before everything else: the attributes of its tag. */
    public void onInflate(Context context, AttributeSet attrs, Bundle savedInstanceState) {
        onInflate(attrs, savedInstanceState);
        mCalled = true;
        if (mActivity != null) onInflate(mActivity, attrs, savedInstanceState);
    }

    public void onInflate(Activity activity, AttributeSet attrs, Bundle savedInstanceState) {
        mCalled = true;
    }

    public void onInflate(AttributeSet attrs, Bundle savedInstanceState) {
        mCalled = true;
    }

    public void onAttach(Context context) {
        mCalled = true;
    }

    public void onAttach(Activity activity) {
        mCalled = true;
    }

    public void onCreate(Bundle savedInstanceState) {
        mCalled = true;
    }

    public View onCreateView(LayoutInflater inflater, ViewGroup container, Bundle savedInstanceState) {
        return null;
    }

    public void onViewCreated(View view, Bundle savedInstanceState) {}

    public void onActivityCreated(Bundle savedInstanceState) {
        mCalled = true;
    }

    public void onViewStateRestored(Bundle savedInstanceState) {
        mCalled = true;
    }

    public void onStart() {
        mCalled = true;
    }

    public void onResume() {
        mCalled = true;
    }

    public void onPause() {
        mCalled = true;
    }

    public void onStop() {
        mCalled = true;
    }

    public void onDestroyView() {
        mCalled = true;
    }

    public void onDestroy() {
        mCalled = true;
    }

    public void onHiddenChanged(boolean hidden) {}

    public void onDetach() {
        mCalled = true;
    }

    public void onActivityResult(int requestCode, int resultCode, Intent data) {}

    public void onRequestPermissionsResult(int requestCode, String[] permissions, int[] grantResults) {}

    public final void requestPermissions(final String[] permissions, final int requestCode) {
        final int[] results = new int[permissions.length];
        for (int i = 0; i < permissions.length; i++) {
            results[i] = mActivity.checkSelfPermission(permissions[i]);
        }
        new android.os.Handler(android.os.Looper.getMainLooper()).post(new Runnable() {
            public void run() {
                onRequestPermissionsResult(requestCode, permissions, results);
            }
        });
    }

    public boolean shouldShowRequestPermissionRationale(String permission) {
        return false;
    }

    public void startActivity(Intent intent) {
        mActivity.startActivity(intent);
    }

    public void startActivityForResult(Intent intent, int requestCode) {
        mActivity.startActivityForResult(intent, requestCode);
    }

    /** Brings the fragment up to a state, through the ones in between. */
    void moveUpTo(int state) {
        if (!isAdded()) return; // removed meanwhile
        if (mState < CREATED && state >= CREATED) {
            mState = CREATED;
            onAttach((Context) mActivity);
            onAttach(mActivity);
            mActivity.onAttachFragment(this);
            onCreate(null);
            // The layout that is being inflated waits for this view; it goes
            // where the tag is, so there is no container to name.
            if (mFromLayout) createView();
        }
        if (mState < ACTIVITY_CREATED && state >= ACTIVITY_CREATED && isAdded()) {
            mState = ACTIVITY_CREATED;
            if (!mFromLayout) {
                if (mContainerId != 0) mContainer = findContainer();
                createView();
            }
            onActivityCreated(null);
            if (mView != null) onViewStateRestored(null);
        }
        if (mState < STARTED && state >= STARTED && isAdded()) {
            mState = STARTED;
            onStart();
        }
        if (mState < RESUMED && state >= RESUMED && isAdded()) {
            mState = RESUMED;
            onResume();
        }
    }

    private ViewGroup findContainer() {
        if (mContainerId == View.NO_ID) {
            throw new IllegalArgumentException("Cannot create fragment " + this + " for a container view with no id");
        }
        final View container = mActivity.findViewById(mContainerId);
        if (container != null) return (ViewGroup) container;
        String name;
        try {
            name = getResources().getResourceName(mContainerId);
        } catch (android.content.res.Resources.NotFoundException e) {
            name = "unknown";
        }
        throw new IllegalArgumentException("No view found for id 0x" + Integer.toHexString(mContainerId)
                + " (" + name + ") for fragment " + this);
    }

    private void createView() {
        mView = onCreateView(onGetLayoutInflater(null), mContainer, null);
        if (mView == null) return;
        if (mContainer != null) mContainer.addView(mView);
        if (mHidden) mView.setVisibility(View.GONE);
        onViewCreated(mView, null);
    }

    void performPause() {
        if (mState < RESUMED) return;
        mState = STARTED;
        onPause();
    }

    void performStop() {
        if (mState < STARTED) return;
        mState = ACTIVITY_CREATED;
        onStop();
    }

    void performRemove() {
        mRemoving = true;
        performPause();
        performStop();
        if (mState != NONE) {
            onDestroyView();
            if (mView != null && mContainer != null) mContainer.removeView(mView);
            mContainer = null;
            mView = null;
            onDestroy();
            onDetach();
        }
        mState = NONE;
        mFromLayout = false;
        mAdded = false;
        mActivity = null;
    }

    void setHidden(boolean hidden) {
        if (mHidden == hidden) return;
        mHidden = hidden;
        if (mView != null) mView.setVisibility(hidden ? View.GONE : View.VISIBLE);
        onHiddenChanged(hidden);
    }

    public String toString() {
        return getClass().getSimpleName() + "{" + Integer.toHexString(System.identityHashCode(this))
                + (mTag != null ? " " + mTag : "") + "}";
    }
}
