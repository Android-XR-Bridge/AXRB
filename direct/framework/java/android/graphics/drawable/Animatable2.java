package android.graphics.drawable;

/** A drawable that moves and tells when it starts and ends. */
public interface Animatable2 extends Animatable {
    void registerAnimationCallback(AnimationCallback callback);

    boolean unregisterAnimationCallback(AnimationCallback callback);

    void clearAnimationCallbacks();

    abstract class AnimationCallback {
        public void onAnimationStart(Drawable drawable) {}

        public void onAnimationEnd(Drawable drawable) {}
    }
}
