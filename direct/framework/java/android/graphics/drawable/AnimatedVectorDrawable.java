package android.graphics.drawable;

import android.R.styleable;
import android.animation.Animator;
import android.animation.AnimatorInflater;
import android.animation.AnimatorListenerAdapter;
import android.animation.AnimatorSet;
import android.animation.ObjectAnimator;
import android.animation.PropertyValuesHolder;
import android.animation.ValueAnimator;
import android.content.Context;
import android.content.ContextWrapper;
import android.content.res.Resources;
import android.content.res.TypedArray;
import android.graphics.Canvas;
import android.util.AttributeSet;
import java.io.IOException;
import java.util.ArrayList;
import org.xmlpull.v1.XmlPullParser;
import org.xmlpull.v1.XmlPullParserException;

/** <animated-vector>: a vector with animators for its groups and paths. (On Android it contains the vector and is none itself.) */
public class AnimatedVectorDrawable extends VectorDrawable implements Animatable2 {
    /** As read from XML; copies share them. */
    private ArrayList<String> mNames = new ArrayList<>();
    private ArrayList<Animator> mAnimators = new ArrayList<>();
    /** The vector as read, while mRoot moves. */
    private Group mStill;
    private AnimatorSet mSet;
    private final ArrayList<AnimationCallback> mCallbacks = new ArrayList<>();

    @Override
    public void inflate(Resources r, XmlPullParser parser, AttributeSet attrs, Resources.Theme theme) throws XmlPullParserException, IOException {
        final TypedArray a = obtainAttributes(r, theme, attrs, styleable.AnimatedVectorDrawable);
        final int vector = a.getResourceId(styleable.AnimatedVectorDrawable_drawable, 0);
        a.recycle();
        if (vector == 0) throw new XmlPullParserException(parser.getPositionDescription() + ": missing drawable");
        if (!(r.getDrawable(vector, theme) instanceof VectorDrawable v)) {
            throw new XmlPullParserException(parser.getPositionDescription() + ": target is not a vector");
        }
        v.copyTo(this);
        final Resources.Theme used = theme != null ? theme : r.newTheme();
        final Context context = new ContextWrapper(null) {
            @Override
            public Resources getResources() {
                return r;
            }

            @Override
            public Resources.Theme getTheme() {
                return used;
            }
        };
        final int depth = parser.getDepth();
        for (int type = parser.next(); type != XmlPullParser.END_DOCUMENT && (type != XmlPullParser.END_TAG || parser.getDepth() > depth); type = parser.next()) {
            if (type != XmlPullParser.START_TAG || !parser.getName().equals("target")) continue;
            final TypedArray t = context.obtainStyledAttributes(attrs, styleable.AnimatedVectorDrawableTarget);
            final int animation = t.getResourceId(styleable.AnimatedVectorDrawableTarget_animation, 0);
            if (animation != 0) {
                mNames.add(t.getString(styleable.AnimatedVectorDrawableTarget_name));
                mAnimators.add(AnimatorInflater.loadAnimator(context, animation));
            }
            t.recycle();
        }
    }

    /** The animators of this drawable, on parts of its own. */
    private AnimatorSet set() {
        if (mSet != null) return mSet;
        mStill = mRoot;
        mRoot = (Group) mRoot.copy();
        final ArrayList<Animator> all = new ArrayList<>();
        for (int i = 0; i < mNames.size(); i++) {
            all.add(mAnimators.get(i).clone());
            aim(all.get(i), mRoot.find(mNames.get(i)));
        }
        mSet = new AnimatorSet();
        mSet.playTogether(all);
        mSet.addListener(new AnimatorListenerAdapter() {
            @Override
            public void onAnimationStart(Animator animation) {
                for (AnimationCallback c : new ArrayList<>(mCallbacks)) c.onAnimationStart(AnimatedVectorDrawable.this);
            }

            @Override
            public void onAnimationEnd(Animator animation) {
                for (AnimationCallback c : new ArrayList<>(mCallbacks)) c.onAnimationEnd(AnimatedVectorDrawable.this);
            }
        });
        return mSet;
    }

    private static void aim(Animator a, Node part) {
        if (a instanceof AnimatorSet) {
            for (Animator child : ((AnimatorSet) a).getChildAnimations()) aim(child, part);
        } else if (a instanceof ObjectAnimator) {
            final PropertyValuesHolder[] values = ((ObjectAnimator) a).getValues();
            for (int i = 0; values != null && i < values.length; i++) values[i].setProperty(new PartProperty(values[i].getPropertyName()));
            a.setTarget(part);
        }
    }

    @Override
    public void start() {
        final AnimatorSet set = set();
        if (set.isStarted()) return;
        set.rewind();
        set.start();
        invalidateSelf();
    }

    @Override
    public void stop() {
        if (mSet != null) mSet.end();
        invalidateSelf();
    }

    public void reset() {
        if (mSet == null) return;
        mSet.cancel();
        mSet.rewind();
        invalidateSelf();
    }

    @Override
    public boolean isRunning() {
        return mSet != null && mSet.isRunning();
    }

    @Override
    public void draw(Canvas canvas) {
        super.draw(canvas);
        if (mSet != null && mSet.isStarted()) invalidateSelf();
    }

    /** What never ends rests while nobody sees it. */
    @Override
    public boolean setVisible(boolean visible, boolean restart) {
        if (mSet != null) rest(mSet, !visible);
        return super.setVisible(visible, restart);
    }

    private static void rest(Animator a, boolean pause) {
        if (a instanceof AnimatorSet) {
            for (Animator child : ((AnimatorSet) a).getChildAnimations()) rest(child, pause);
        } else if (((ValueAnimator) a).getRepeatCount() == ValueAnimator.INFINITE) {
            if (pause) a.pause(); else a.resume();
        }
    }

    @Override
    public void registerAnimationCallback(AnimationCallback callback) {
        if (callback != null && !mCallbacks.contains(callback)) mCallbacks.add(callback);
    }

    @Override
    public boolean unregisterAnimationCallback(AnimationCallback callback) {
        return mCallbacks.remove(callback);
    }

    @Override
    public void clearAnimationCallbacks() {
        mCallbacks.clear();
    }

    @Override
    VectorDrawable copy() {
        final AnimatedVectorDrawable d = new AnimatedVectorDrawable();
        copyTo(d);
        if (mStill != null) d.mRoot = mStill;
        d.mNames = mNames;
        d.mAnimators = mAnimators;
        return d;
    }
}
