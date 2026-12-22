package android.view.accessibility;

import android.os.Parcelable;
import android.view.View;
import java.util.ArrayList;
import java.util.List;

/** Event state shared by AccessibilityEvent and its appended records. */
public class AccessibilityRecord {
    private static final int UNDEFINED = -1;

    boolean mChecked;
    boolean mEnabled = true;
    boolean mPassword;
    boolean mFullScreen;
    boolean mScrollable;
    boolean mImportantForAccessibility = true;
    int mItemCount = UNDEFINED;
    int mCurrentItemIndex = UNDEFINED;
    int mFromIndex = UNDEFINED;
    int mToIndex = UNDEFINED;
    int mScrollX;
    int mScrollY;
    int mMaxScrollX;
    int mMaxScrollY;
    int mScrollDeltaX = UNDEFINED;
    int mScrollDeltaY = UNDEFINED;
    int mAddedCount = UNDEFINED;
    int mRemovedCount = UNDEFINED;
    CharSequence mClassName;
    CharSequence mContentDescription;
    CharSequence mBeforeText;
    Parcelable mParcelableData;
    final List<CharSequence> mText = new ArrayList<CharSequence>();

    public AccessibilityRecord() {}

    public AccessibilityRecord(AccessibilityRecord record) {
        init(record);
    }

    void init(AccessibilityRecord r) {
        mChecked = r.mChecked;
        mEnabled = r.mEnabled;
        mPassword = r.mPassword;
        mFullScreen = r.mFullScreen;
        mScrollable = r.mScrollable;
        mImportantForAccessibility = r.mImportantForAccessibility;
        mItemCount = r.mItemCount;
        mCurrentItemIndex = r.mCurrentItemIndex;
        mFromIndex = r.mFromIndex;
        mToIndex = r.mToIndex;
        mScrollX = r.mScrollX;
        mScrollY = r.mScrollY;
        mMaxScrollX = r.mMaxScrollX;
        mMaxScrollY = r.mMaxScrollY;
        mScrollDeltaX = r.mScrollDeltaX;
        mScrollDeltaY = r.mScrollDeltaY;
        mAddedCount = r.mAddedCount;
        mRemovedCount = r.mRemovedCount;
        mClassName = r.mClassName;
        mContentDescription = r.mContentDescription;
        mBeforeText = r.mBeforeText;
        mParcelableData = r.mParcelableData;
        mText.clear();
        mText.addAll(r.mText);
    }

    @Deprecated
    public static AccessibilityRecord obtain() {
        return new AccessibilityRecord();
    }

    @Deprecated
    public static AccessibilityRecord obtain(AccessibilityRecord record) {
        return new AccessibilityRecord(record);
    }

    @Deprecated
    public void recycle() {}

    /** The node tree is not available (accessibility is off), so the source is not kept. */
    public void setSource(View source) {}

    public void setSource(View root, int virtualDescendantId) {}

    public int getWindowId() {
        return -1;
    }

    public boolean isChecked() {
        return mChecked;
    }

    public void setChecked(boolean isChecked) {
        mChecked = isChecked;
    }

    public boolean isEnabled() {
        return mEnabled;
    }

    public void setEnabled(boolean isEnabled) {
        mEnabled = isEnabled;
    }

    public boolean isPassword() {
        return mPassword;
    }

    public void setPassword(boolean isPassword) {
        mPassword = isPassword;
    }

    public boolean isFullScreen() {
        return mFullScreen;
    }

    public void setFullScreen(boolean isFullScreen) {
        mFullScreen = isFullScreen;
    }

    public boolean isScrollable() {
        return mScrollable;
    }

    public void setScrollable(boolean scrollable) {
        mScrollable = scrollable;
    }

    public boolean isImportantForAccessibility() {
        return mImportantForAccessibility;
    }

    public int getItemCount() {
        return mItemCount;
    }

    public void setItemCount(int itemCount) {
        mItemCount = itemCount;
    }

    public int getCurrentItemIndex() {
        return mCurrentItemIndex;
    }

    public void setCurrentItemIndex(int currentItemIndex) {
        mCurrentItemIndex = currentItemIndex;
    }

    public int getFromIndex() {
        return mFromIndex;
    }

    public void setFromIndex(int fromIndex) {
        mFromIndex = fromIndex;
    }

    public int getToIndex() {
        return mToIndex;
    }

    public void setToIndex(int toIndex) {
        mToIndex = toIndex;
    }

    public int getScrollX() {
        return mScrollX;
    }

    public void setScrollX(int scrollX) {
        mScrollX = scrollX;
    }

    public int getScrollY() {
        return mScrollY;
    }

    public void setScrollY(int scrollY) {
        mScrollY = scrollY;
    }

    public int getScrollDeltaX() {
        return mScrollDeltaX;
    }

    public void setScrollDeltaX(int scrollDeltaX) {
        mScrollDeltaX = scrollDeltaX;
    }

    public int getScrollDeltaY() {
        return mScrollDeltaY;
    }

    public void setScrollDeltaY(int scrollDeltaY) {
        mScrollDeltaY = scrollDeltaY;
    }

    public int getMaxScrollX() {
        return mMaxScrollX;
    }

    public void setMaxScrollX(int maxScrollX) {
        mMaxScrollX = maxScrollX;
    }

    public int getMaxScrollY() {
        return mMaxScrollY;
    }

    public void setMaxScrollY(int maxScrollY) {
        mMaxScrollY = maxScrollY;
    }

    public int getAddedCount() {
        return mAddedCount;
    }

    public void setAddedCount(int addedCount) {
        mAddedCount = addedCount;
    }

    public int getRemovedCount() {
        return mRemovedCount;
    }

    public void setRemovedCount(int removedCount) {
        mRemovedCount = removedCount;
    }

    public CharSequence getClassName() {
        return mClassName;
    }

    public void setClassName(CharSequence className) {
        mClassName = className;
    }

    public List<CharSequence> getText() {
        return mText;
    }

    public CharSequence getBeforeText() {
        return mBeforeText;
    }

    public void setBeforeText(CharSequence beforeText) {
        mBeforeText = beforeText;
    }

    public CharSequence getContentDescription() {
        return mContentDescription;
    }

    public void setContentDescription(CharSequence contentDescription) {
        mContentDescription = contentDescription;
    }

    public Parcelable getParcelableData() {
        return mParcelableData;
    }

    public void setParcelableData(Parcelable parcelableData) {
        mParcelableData = parcelableData;
    }

    @Override
    public String toString() {
        return " [ ClassName: " + mClassName + "; Text: " + mText + "; ContentDescription: " + mContentDescription
                + "; ItemCount: " + mItemCount + "; CurrentItemIndex: " + mCurrentItemIndex + "; Checked: "
                + mChecked + "; Enabled: " + mEnabled + "; Password: " + mPassword + "; Scrollable: " + mScrollable
                + " ]";
    }
}
