package android.animation;

import android.util.StateSet;
import android.view.View;
import java.util.ArrayList;

/** Animators for the states of a view. The first whose states fit runs when the view gets there. */
public class StateListAnimator implements Cloneable {
    private ArrayList<int[]> mStates = new ArrayList<>();
    private ArrayList<Animator> mAnimators = new ArrayList<>();
    private AnimatorListenerAdapter mEnd = whenEnded();
    private View mView;
    private Animator mCurrent;
    private Animator mRunning;

    public void addState(int[] specs, Animator animator) {
        animator.addListener(mEnd);
        mStates.add(specs);
        mAnimators.add(animator);
    }

    /** Lets go of the view: the next start then takes it where it is. */
    private AnimatorListenerAdapter whenEnded() {
        return new AnimatorListenerAdapter() {
            @Override
            public void onAnimationEnd(Animator animation) {
                animation.setTarget(null);
                if (mRunning == animation) mRunning = null;
            }
        };
    }

    /** Runtime-internal: View. */
    public View getTarget() {
        return mView;
    }

    /** Runtime-internal: View. */
    public void setTarget(View view) {
        if (view == mView) return;
        if (mView != null) {
            for (Animator a : mAnimators) a.setTarget(null);
            mCurrent = null;
            mRunning = null;
        }
        mView = view;
    }

    /** Runtime-internal: View. */
    public void setState(int[] state) {
        Animator match = null;
        for (int i = 0; match == null && i < mStates.size(); i++) {
            if (StateSet.stateSetMatches(mStates.get(i), state)) match = mAnimators.get(i);
        }
        if (match == mCurrent) return;
        if (mRunning != null) mRunning.cancel();
        mCurrent = match;
        mRunning = match;
        if (match == null) return;
        match.setTarget(mView);
        match.start();
    }

    public void jumpToCurrentState() {
        if (mRunning != null) mRunning.end();
    }

    @Override
    public StateListAnimator clone() {
        try {
            final StateListAnimator copy = (StateListAnimator) super.clone();
            copy.mStates = new ArrayList<>();
            copy.mAnimators = new ArrayList<>();
            copy.mEnd = copy.whenEnded();
            copy.mView = null;
            copy.mCurrent = null;
            copy.mRunning = null;
            for (int i = 0; i < mStates.size(); i++) {
                final Animator a = mAnimators.get(i).clone();
                a.removeListener(mEnd);
                copy.addState(mStates.get(i), a);
            }
            return copy;
        } catch (CloneNotSupportedException e) {
            throw new AssertionError(e);
        }
    }
}
