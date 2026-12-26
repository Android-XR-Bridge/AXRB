package android.animation;

import android.R.styleable;
import android.content.Context;
import android.content.res.Resources.NotFoundException;
import android.content.res.TypedArray;
import android.content.res.XmlResourceParser;
import android.util.AttributeSet;
import android.util.PathParser;
import android.util.StateSet;
import android.util.TypedValue;
import android.util.Xml;
import android.view.InflateException;
import android.view.animation.AnimationUtils;
import java.io.IOException;
import java.util.ArrayList;
import org.xmlpull.v1.XmlPullParser;
import org.xmlpull.v1.XmlPullParserException;

/** Makes animators from XML. */
public class AnimatorInflater {
    /** android:valueType, and none given. */
    private static final int FLOAT = 0, INT = 1, PATH = 2, COLOR = 3, NONE = 4;

    public static Animator loadAnimator(Context context, int id) throws NotFoundException {
        try (XmlResourceParser parser = context.getResources().getAnimation(id)) {
            return read(context, parser, null);
        } catch (XmlPullParserException | IOException e) {
            throw new NotFoundException("Can't load animation resource ID #0x" + Integer.toHexString(id), e);
        }
    }

    public static StateListAnimator loadStateListAnimator(Context context, int id) throws NotFoundException {
        try (XmlResourceParser parser = context.getResources().getAnimation(id)) {
            final AttributeSet attrs = Xml.asAttributeSet(parser);
            final StateListAnimator all = new StateListAnimator();
            for (int type = parser.next(); type != XmlPullParser.END_DOCUMENT; type = parser.next()) {
                if (type != XmlPullParser.START_TAG || !parser.getName().equals("item")) continue;
                final int[] states = new int[attrs.getAttributeCount()];
                int count = 0;
                Animator animator = null;
                for (int i = 0; i < states.length; i++) {
                    final int name = attrs.getAttributeNameResource(i);
                    if (name == android.R.attr.animation) {
                        animator = loadAnimator(context, attrs.getAttributeResourceValue(i, 0));
                    } else if (name != 0) {
                        states[count++] = attrs.getAttributeBooleanValue(i, false) ? name : -name;
                    }
                }
                if (animator == null) animator = read(context, parser, null);
                if (animator == null) throw new NotFoundException("animation state item must have a valid animation");
                all.addState(StateSet.trimStateSet(states, count), animator);
            }
            return all;
        } catch (XmlPullParserException | IOException e) {
            throw new NotFoundException("Can't load state list animator resource ID #0x" + Integer.toHexString(id), e);
        }
    }

    /** The animators inside the parser's tag: puts them into the set, if there is one, and returns the last. */
    private static Animator read(Context context, XmlPullParser parser, AnimatorSet set) throws XmlPullParserException, IOException {
        final AttributeSet attrs = Xml.asAttributeSet(parser);
        final ArrayList<Animator> all = new ArrayList<>();
        boolean inTurn = false;
        if (set != null) {
            final TypedArray a = context.obtainStyledAttributes(attrs, styleable.AnimatorSet);
            inTurn = a.getInt(styleable.AnimatorSet_ordering, 0) != 0;
            a.recycle();
        }
        Animator last = null;
        final int depth = parser.getDepth();
        for (int type = parser.next(); type != XmlPullParser.END_DOCUMENT && (type != XmlPullParser.END_TAG || parser.getDepth() > depth); type = parser.next()) {
            if (type != XmlPullParser.START_TAG) continue;
            switch (parser.getName()) {
                case "objectAnimator":
                    all.add(last = animator(context, attrs, new ObjectAnimator()));
                    break;
                case "animator":
                    all.add(last = animator(context, attrs, new ValueAnimator()));
                    break;
                case "set":
                    all.add(last = new AnimatorSet());
                    read(context, parser, (AnimatorSet) last);
                    break;
                case "propertyValuesHolder":
                    final PropertyValuesHolder[] holders = holders(context, parser, attrs);
                    if (holders.length > 0 && last instanceof ValueAnimator) ((ValueAnimator) last).setValues(holders);
                    break;
                default:
                    throw new RuntimeException("Unknown animator name: " + parser.getName());
            }
        }
        if (all.isEmpty() || set == null) return last;
        if (inTurn) set.playSequentially(all); else set.playTogether(all);
        return last;
    }

    private static ValueAnimator animator(Context context, AttributeSet attrs, ValueAnimator animator) {
        final TypedArray a = context.obtainStyledAttributes(attrs, styleable.Animator);
        int type = a.getInt(styleable.Animator_valueType, NONE);
        final PropertyValuesHolder values = values(a, "", type, styleable.Animator_valueFrom, styleable.Animator_valueTo);
        if (values != null) animator.setValues(values);
        animator.setDuration(a.getInt(styleable.Animator_duration, 300));
        animator.setStartDelay(a.getInt(styleable.Animator_startOffset, 0));
        animator.setRepeatCount(a.getInt(styleable.Animator_repeatCount, 0));
        animator.setRepeatMode(a.getInt(styleable.Animator_repeatMode, ValueAnimator.RESTART));
        final int pace = a.getResourceId(styleable.Animator_interpolator, 0);
        if (pace != 0) animator.setInterpolator(AnimationUtils.loadInterpolator(context, pace));
        a.recycle();
        if (!(animator instanceof ObjectAnimator)) return animator;

        final TypedArray p = context.obtainStyledAttributes(attrs, styleable.PropertyAnimator);
        final String path = p.getString(styleable.PropertyAnimator_pathData);
        if (path == null) {
            ((ObjectAnimator) animator).setPropertyName(p.getString(styleable.PropertyAnimator_propertyName));
        } else {
            final String x = p.getString(styleable.PropertyAnimator_propertyXName), y = p.getString(styleable.PropertyAnimator_propertyYName);
            if (x == null && y == null) throw new InflateException(p.getPositionDescription() + " propertyXName or propertyYName is needed for PathData");
            final PropertyValuesHolder[] both = PropertyValuesHolder.alongPath(x, y, PathParser.createPathFromPathData(path), type == INT || type == COLOR);
            animator.setValues(x == null ? new PropertyValuesHolder[] {both[1]} : y == null ? new PropertyValuesHolder[] {both[0]} : both);
        }
        p.recycle();
        return animator;
    }

    /** This propertyValuesHolder and those after it. */
    private static PropertyValuesHolder[] holders(Context context, XmlPullParser parser, AttributeSet attrs) throws XmlPullParserException, IOException {
        final ArrayList<PropertyValuesHolder> all = new ArrayList<>();
        final int depth = parser.getDepth();
        for (int event = XmlPullParser.START_TAG; event != XmlPullParser.END_DOCUMENT && parser.getDepth() >= depth; event = parser.next()) {
            if (event != XmlPullParser.START_TAG || !parser.getName().equals("propertyValuesHolder")) continue;
            final TypedArray a = context.obtainStyledAttributes(attrs, styleable.PropertyValuesHolder);
            final String name = a.getString(styleable.PropertyValuesHolder_propertyName);
            final int type = a.getInt(styleable.PropertyValuesHolder_valueType, NONE);
            PropertyValuesHolder values = keyframes(context, parser, attrs, name, type);
            if (values == null) values = values(a, name, type, styleable.PropertyValuesHolder_valueFrom, styleable.PropertyValuesHolder_valueTo);
            if (values != null) all.add(values);
            a.recycle();
        }
        return all.toArray(new PropertyValuesHolder[0]);
    }

    /** The keyframes inside this propertyValuesHolder, null without any. */
    private static PropertyValuesHolder keyframes(Context context, XmlPullParser parser, AttributeSet attrs, String name, int type) throws XmlPullParserException, IOException {
        final ArrayList<Keyframe> all = new ArrayList<>();
        final int depth = parser.getDepth();
        while (parser.next() != XmlPullParser.END_TAG || parser.getDepth() > depth) {
            if (parser.getEventType() != XmlPullParser.START_TAG || !parser.getName().equals("keyframe")) continue;
            final TypedArray a = context.obtainStyledAttributes(attrs, styleable.Keyframe);
            final TypedValue value = a.peekValue(styleable.Keyframe_value);
            if (type == NONE) type = isColor(value) ? COLOR : FLOAT;
            final Keyframe k = keyframe(type, a.getFloat(styleable.Keyframe_fraction, -1));
            if (value != null) k.setValue(type == FLOAT ? (Object) a.getFloat(styleable.Keyframe_value, 0) : (Object) a.getInt(styleable.Keyframe_value, 0));
            final int pace = a.getResourceId(styleable.Keyframe_interpolator, 0);
            if (pace != 0) k.setInterpolator(AnimationUtils.loadInterpolator(context, pace));
            all.add(k);
            a.recycle();
        }
        if (all.isEmpty()) return null;

        // The first is at 0 and the last at 1. If they say otherwise, the target's own value is there.
        final Keyframe first = all.get(0), last = all.get(all.size() - 1);
        if (last.getFraction() < 0) last.setFraction(1); else if (last.getFraction() < 1) all.add(keyframe(type, 1));
        if (first.getFraction() < 0) first.setFraction(0); else if (first.getFraction() > 0) all.add(0, keyframe(type, 0));
        // Those without a time are spread evenly between their neighbours.
        for (int i = 1; i < all.size(); i++) {
            if (all.get(i).getFraction() >= 0) continue;
            int next = i + 1;
            while (all.get(next).getFraction() < 0) next++;
            final float before = all.get(i - 1).getFraction(), step = (all.get(next).getFraction() - before) / (next - i + 1);
            for (; i < next; i++) all.get(i).setFraction(all.get(i - 1).getFraction() + step);
        }
        final PropertyValuesHolder values = PropertyValuesHolder.ofKeyframe(name, all.toArray(new Keyframe[0]));
        if (type == COLOR) values.setEvaluator(ArgbEvaluator.getInstance());
        return values;
    }

    private static Keyframe keyframe(int type, float fraction) {
        return type == FLOAT ? Keyframe.ofFloat(fraction) : Keyframe.ofInt(fraction);
    }

    private static boolean isColor(TypedValue v) {
        return v != null && v.type >= TypedValue.TYPE_FIRST_COLOR_INT && v.type <= TypedValue.TYPE_LAST_COLOR_INT;
    }

    /** From valueFrom to valueTo, if both are there. */
    private static PropertyValuesHolder values(TypedArray a, String name, int type, int from, int to) {
        final TypedValue start = a.peekValue(from), end = a.peekValue(to);
        if (type == NONE) type = isColor(start) || isColor(end) ? COLOR : FLOAT;
        if (type == PATH) {
            final PathParser.PathData first = start == null ? null : new PathParser.PathData(a.getString(from)), last = end == null ? null : new PathParser.PathData(a.getString(to));
            if (first == null && last == null) return null;
            if (first != null && last != null && !first.canMorph(last)) throw new InflateException(" Can't morph from " + a.getString(from) + " to " + a.getString(to));
            final TypeEvaluator<PathParser.PathData> between = (t, x, y) -> x.towards(y, t);
            return PropertyValuesHolder.ofObject(name, between, first == null || last == null ? new Object[] {first == null ? last : first} : new Object[] {first, last});
        }
        final int[] both = start == null ? new int[] {to} : end == null ? new int[] {from} : new int[] {from, to};
        if (type == FLOAT) {
            final float[] values = new float[both.length];
            for (int i = 0; i < both.length; i++) values[i] = a.getType(both[i]) == TypedValue.TYPE_DIMENSION ? a.getDimension(both[i], 0) : a.getFloat(both[i], 0);
            return PropertyValuesHolder.ofFloat(name, values);
        }
        if (start == null && end == null) return null;
        final int[] values = new int[both.length];
        for (int i = 0; i < both.length; i++) values[i] = a.getType(both[i]) == TypedValue.TYPE_DIMENSION ? (int) a.getDimension(both[i], 0) : a.getInt(both[i], 0);
        final PropertyValuesHolder p = PropertyValuesHolder.ofInt(name, values);
        if (type == COLOR) p.setEvaluator(ArgbEvaluator.getInstance());
        return p;
    }
}
