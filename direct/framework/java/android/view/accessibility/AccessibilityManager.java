package android.view.accessibility;

import android.content.Context;
import android.os.Handler;
import java.util.ArrayList;
import java.util.List;

/** Accessibility is off: no services, no touch exploration, and the state never changes. */
public final class AccessibilityManager {
    public static final int FLAG_CONTENT_ICONS = 1;
    public static final int FLAG_CONTENT_TEXT = 2;
    public static final int FLAG_CONTENT_CONTROLS = 4;

    public interface AccessibilityStateChangeListener {
        void onAccessibilityStateChanged(boolean enabled);
    }

    public interface TouchExplorationStateChangeListener {
        void onTouchExplorationStateChanged(boolean enabled);
    }

    private final Context mContext;

    public AccessibilityManager(Context context) {
        mContext = context;
    }

    public boolean isEnabled() {
        return false;
    }

    public boolean isTouchExplorationEnabled() {
        return false;
    }

    /** Like Android, sending while accessibility is off is a programming error. */
    public void sendAccessibilityEvent(AccessibilityEvent event) {
        throw new IllegalStateException("Accessibility off. Did you forget to check that?");
    }

    public void interrupt() {
        throw new IllegalStateException("Accessibility off. Did you forget to check that?");
    }

    /** Lists AccessibilityServiceInfo; always empty. */
    @SuppressWarnings("rawtypes")
    public List getInstalledAccessibilityServiceList() {
        return new ArrayList();
    }

    @SuppressWarnings("rawtypes")
    public List getEnabledAccessibilityServiceList(int feedbackTypeFlags) {
        return new ArrayList();
    }

    @Deprecated
    @SuppressWarnings("rawtypes")
    public List getAccessibilityServiceList() {
        return new ArrayList();
    }

    public boolean addAccessibilityStateChangeListener(AccessibilityStateChangeListener listener) {
        return true;
    }

    public void addAccessibilityStateChangeListener(AccessibilityStateChangeListener listener, Handler handler) {}

    public boolean removeAccessibilityStateChangeListener(AccessibilityStateChangeListener listener) {
        return true;
    }

    public boolean addTouchExplorationStateChangeListener(TouchExplorationStateChangeListener listener) {
        return true;
    }

    public void addTouchExplorationStateChangeListener(TouchExplorationStateChangeListener listener,
            Handler handler) {}

    public boolean removeTouchExplorationStateChangeListener(TouchExplorationStateChangeListener listener) {
        return true;
    }

    public int getRecommendedTimeoutMillis(int originalTimeout, int uiContentFlags) {
        return originalTimeout;
    }
}
