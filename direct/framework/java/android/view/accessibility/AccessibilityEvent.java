package android.view.accessibility;

import android.os.Parcel;
import android.os.Parcelable;
import java.util.ArrayList;

public final class AccessibilityEvent extends AccessibilityRecord implements Parcelable {
    public static final int INVALID_POSITION = -1;
    @Deprecated
    public static final int MAX_TEXT_LENGTH = 500;

    public static final int TYPE_VIEW_CLICKED = 1 << 0;
    public static final int TYPE_VIEW_LONG_CLICKED = 1 << 1;
    public static final int TYPE_VIEW_SELECTED = 1 << 2;
    public static final int TYPE_VIEW_FOCUSED = 1 << 3;
    public static final int TYPE_VIEW_TEXT_CHANGED = 1 << 4;
    public static final int TYPE_WINDOW_STATE_CHANGED = 1 << 5;
    public static final int TYPE_NOTIFICATION_STATE_CHANGED = 1 << 6;
    public static final int TYPE_VIEW_HOVER_ENTER = 1 << 7;
    public static final int TYPE_VIEW_HOVER_EXIT = 1 << 8;
    public static final int TYPE_TOUCH_EXPLORATION_GESTURE_START = 1 << 9;
    public static final int TYPE_TOUCH_EXPLORATION_GESTURE_END = 1 << 10;
    public static final int TYPE_WINDOW_CONTENT_CHANGED = 1 << 11;
    public static final int TYPE_VIEW_SCROLLED = 1 << 12;
    public static final int TYPE_VIEW_TEXT_SELECTION_CHANGED = 1 << 13;
    public static final int TYPE_ANNOUNCEMENT = 1 << 14;
    public static final int TYPE_VIEW_ACCESSIBILITY_FOCUSED = 1 << 15;
    public static final int TYPE_VIEW_ACCESSIBILITY_FOCUS_CLEARED = 1 << 16;
    public static final int TYPE_VIEW_TEXT_TRAVERSED_AT_MOVEMENT_GRANULARITY = 1 << 17;
    public static final int TYPE_GESTURE_DETECTION_START = 1 << 18;
    public static final int TYPE_GESTURE_DETECTION_END = 1 << 19;
    public static final int TYPE_TOUCH_INTERACTION_START = 1 << 20;
    public static final int TYPE_TOUCH_INTERACTION_END = 1 << 21;
    public static final int TYPE_WINDOWS_CHANGED = 1 << 22;
    public static final int TYPE_VIEW_CONTEXT_CLICKED = 1 << 23;
    public static final int TYPE_ASSIST_READING_CONTEXT = 1 << 24;
    public static final int TYPES_ALL_MASK = 0xFFFFFFFF;

    public static final int CONTENT_CHANGE_TYPE_UNDEFINED = 0;
    public static final int CONTENT_CHANGE_TYPE_SUBTREE = 1 << 0;
    public static final int CONTENT_CHANGE_TYPE_TEXT = 1 << 1;
    public static final int CONTENT_CHANGE_TYPE_CONTENT_DESCRIPTION = 1 << 2;
    public static final int CONTENT_CHANGE_TYPE_PANE_TITLE = 1 << 3;
    public static final int CONTENT_CHANGE_TYPE_PANE_APPEARED = 1 << 4;
    public static final int CONTENT_CHANGE_TYPE_PANE_DISAPPEARED = 1 << 5;
    public static final int CONTENT_CHANGE_TYPE_STATE_DESCRIPTION = 1 << 6;
    public static final int CONTENT_CHANGE_TYPE_DRAG_STARTED = 1 << 7;
    public static final int CONTENT_CHANGE_TYPE_DRAG_DROPPED = 1 << 8;
    public static final int CONTENT_CHANGE_TYPE_DRAG_CANCELLED = 1 << 9;

    public static final int WINDOWS_CHANGE_ADDED = 1 << 0;
    public static final int WINDOWS_CHANGE_REMOVED = 1 << 1;
    public static final int WINDOWS_CHANGE_TITLE = 1 << 2;
    public static final int WINDOWS_CHANGE_BOUNDS = 1 << 3;
    public static final int WINDOWS_CHANGE_LAYER = 1 << 4;
    public static final int WINDOWS_CHANGE_ACTIVE = 1 << 5;
    public static final int WINDOWS_CHANGE_FOCUSED = 1 << 6;
    public static final int WINDOWS_CHANGE_ACCESSIBILITY_FOCUSED = 1 << 7;
    public static final int WINDOWS_CHANGE_PARENT = 1 << 8;
    public static final int WINDOWS_CHANGE_CHILDREN = 1 << 9;
    public static final int WINDOWS_CHANGE_PIP = 1 << 10;

    private static final String[] TYPE_NAMES = {
        "TYPE_VIEW_CLICKED", "TYPE_VIEW_LONG_CLICKED", "TYPE_VIEW_SELECTED", "TYPE_VIEW_FOCUSED",
        "TYPE_VIEW_TEXT_CHANGED", "TYPE_WINDOW_STATE_CHANGED", "TYPE_NOTIFICATION_STATE_CHANGED",
        "TYPE_VIEW_HOVER_ENTER", "TYPE_VIEW_HOVER_EXIT", "TYPE_TOUCH_EXPLORATION_GESTURE_START",
        "TYPE_TOUCH_EXPLORATION_GESTURE_END", "TYPE_WINDOW_CONTENT_CHANGED", "TYPE_VIEW_SCROLLED",
        "TYPE_VIEW_TEXT_SELECTION_CHANGED", "TYPE_ANNOUNCEMENT", "TYPE_VIEW_ACCESSIBILITY_FOCUSED",
        "TYPE_VIEW_ACCESSIBILITY_FOCUS_CLEARED", "TYPE_VIEW_TEXT_TRAVERSED_AT_MOVEMENT_GRANULARITY",
        "TYPE_GESTURE_DETECTION_START", "TYPE_GESTURE_DETECTION_END", "TYPE_TOUCH_INTERACTION_START",
        "TYPE_TOUCH_INTERACTION_END", "TYPE_WINDOWS_CHANGED", "TYPE_VIEW_CONTEXT_CLICKED",
        "TYPE_ASSIST_READING_CONTEXT",
    };

    public static final Parcelable.Creator<AccessibilityEvent> CREATOR = new Parcelable.Creator<AccessibilityEvent>() {
        public AccessibilityEvent createFromParcel(Parcel in) {
            AccessibilityEvent e = new AccessibilityEvent(in.readInt());
            e.mEventTime = in.readLong();
            e.mPackageName = in.readCharSequence();
            e.mContentChangeTypes = in.readInt();
            e.mWindowChanges = in.readInt();
            e.mMovementGranularity = in.readInt();
            e.mAction = in.readInt();
            readRecord(in, e);
            int records = in.readInt();
            for (int i = 0; i < records; i++) {
                AccessibilityRecord r = new AccessibilityRecord();
                readRecord(in, r);
                e.appendRecord(r);
            }
            return e;
        }

        public AccessibilityEvent[] newArray(int size) {
            return new AccessibilityEvent[size];
        }
    };

    private int mEventType;
    private long mEventTime;
    private CharSequence mPackageName;
    private int mContentChangeTypes;
    private int mWindowChanges;
    private int mMovementGranularity;
    private int mAction;
    private ArrayList<AccessibilityRecord> mRecords;

    public AccessibilityEvent() {}

    public AccessibilityEvent(int eventType) {
        mEventType = eventType;
    }

    public AccessibilityEvent(AccessibilityEvent event) {
        init(event);
        mEventType = event.mEventType;
        mEventTime = event.mEventTime;
        mPackageName = event.mPackageName;
        mContentChangeTypes = event.mContentChangeTypes;
        mWindowChanges = event.mWindowChanges;
        mMovementGranularity = event.mMovementGranularity;
        mAction = event.mAction;
        if (event.mRecords != null) {
            mRecords = new ArrayList<AccessibilityRecord>();
            for (AccessibilityRecord r : event.mRecords) mRecords.add(new AccessibilityRecord(r));
        }
    }

    @Deprecated
    public static AccessibilityEvent obtain() {
        return new AccessibilityEvent();
    }

    @Deprecated
    public static AccessibilityEvent obtain(int eventType) {
        return new AccessibilityEvent(eventType);
    }

    @Deprecated
    public static AccessibilityEvent obtain(AccessibilityEvent event) {
        return new AccessibilityEvent(event);
    }

    @Deprecated
    @Override
    public void recycle() {}

    public int getRecordCount() {
        return mRecords != null ? mRecords.size() : 0;
    }

    public void appendRecord(AccessibilityRecord record) {
        if (mRecords == null) mRecords = new ArrayList<AccessibilityRecord>();
        mRecords.add(record);
    }

    public AccessibilityRecord getRecord(int index) {
        if (mRecords == null) throw new IndexOutOfBoundsException("Invalid index " + index + ", size is 0");
        return mRecords.get(index);
    }

    public int getEventType() {
        return mEventType;
    }

    public void setEventType(int eventType) {
        mEventType = eventType;
    }

    public long getEventTime() {
        return mEventTime;
    }

    public void setEventTime(long eventTime) {
        mEventTime = eventTime;
    }

    public CharSequence getPackageName() {
        return mPackageName;
    }

    public void setPackageName(CharSequence packageName) {
        mPackageName = packageName;
    }

    public int getContentChangeTypes() {
        return mContentChangeTypes;
    }

    public void setContentChangeTypes(int changeTypes) {
        mContentChangeTypes = changeTypes;
    }

    public int getWindowChanges() {
        return mWindowChanges;
    }

    public int getMovementGranularity() {
        return mMovementGranularity;
    }

    public void setMovementGranularity(int granularity) {
        mMovementGranularity = granularity;
    }

    public int getAction() {
        return mAction;
    }

    public void setAction(int action) {
        mAction = action;
    }

    public static String eventTypeToString(int eventType) {
        if (eventType == TYPES_ALL_MASK) return "TYPES_ALL_MASK";
        StringBuilder sb = new StringBuilder();
        int count = 0;
        for (int bit = 0; bit < 32; bit++) {
            if ((eventType & (1 << bit)) == 0) continue;
            if (count++ > 0) sb.append(", ");
            sb.append(bit < TYPE_NAMES.length ? TYPE_NAMES[bit] : "0x" + Integer.toHexString(1 << bit));
        }
        if (count == 0) return "0";
        return count > 1 ? "[" + sb + "]" : sb.toString();
    }

    private static void writeRecord(Parcel out, AccessibilityRecord r) {
        out.writeBoolean(r.mChecked);
        out.writeBoolean(r.mEnabled);
        out.writeBoolean(r.mPassword);
        out.writeBoolean(r.mFullScreen);
        out.writeBoolean(r.mScrollable);
        out.writeBoolean(r.mImportantForAccessibility);
        out.writeInt(r.mItemCount);
        out.writeInt(r.mCurrentItemIndex);
        out.writeInt(r.mFromIndex);
        out.writeInt(r.mToIndex);
        out.writeInt(r.mScrollX);
        out.writeInt(r.mScrollY);
        out.writeInt(r.mMaxScrollX);
        out.writeInt(r.mMaxScrollY);
        out.writeInt(r.mScrollDeltaX);
        out.writeInt(r.mScrollDeltaY);
        out.writeInt(r.mAddedCount);
        out.writeInt(r.mRemovedCount);
        out.writeCharSequence(r.mClassName);
        out.writeCharSequence(r.mContentDescription);
        out.writeCharSequence(r.mBeforeText);
        out.writeParcelable(r.mParcelableData, 0);
        out.writeInt(r.mText.size());
        for (CharSequence t : r.mText) out.writeCharSequence(t);
    }

    private static void readRecord(Parcel in, AccessibilityRecord r) {
        r.mChecked = in.readBoolean();
        r.mEnabled = in.readBoolean();
        r.mPassword = in.readBoolean();
        r.mFullScreen = in.readBoolean();
        r.mScrollable = in.readBoolean();
        r.mImportantForAccessibility = in.readBoolean();
        r.mItemCount = in.readInt();
        r.mCurrentItemIndex = in.readInt();
        r.mFromIndex = in.readInt();
        r.mToIndex = in.readInt();
        r.mScrollX = in.readInt();
        r.mScrollY = in.readInt();
        r.mMaxScrollX = in.readInt();
        r.mMaxScrollY = in.readInt();
        r.mScrollDeltaX = in.readInt();
        r.mScrollDeltaY = in.readInt();
        r.mAddedCount = in.readInt();
        r.mRemovedCount = in.readInt();
        r.mClassName = in.readCharSequence();
        r.mContentDescription = in.readCharSequence();
        r.mBeforeText = in.readCharSequence();
        r.mParcelableData = in.readParcelable(null);
        int n = in.readInt();
        r.mText.clear();
        for (int i = 0; i < n; i++) r.mText.add(in.readCharSequence());
    }

    public int describeContents() {
        return 0;
    }

    public void writeToParcel(Parcel out, int flags) {
        out.writeInt(mEventType);
        out.writeLong(mEventTime);
        out.writeCharSequence(mPackageName);
        out.writeInt(mContentChangeTypes);
        out.writeInt(mWindowChanges);
        out.writeInt(mMovementGranularity);
        out.writeInt(mAction);
        writeRecord(out, this);
        int n = getRecordCount();
        out.writeInt(n);
        for (int i = 0; i < n; i++) writeRecord(out, mRecords.get(i));
    }

    @Override
    public String toString() {
        return "EventType: " + eventTypeToString(mEventType) + "; EventTime: " + mEventTime + "; PackageName: "
                + mPackageName + "; MovementGranularity: " + mMovementGranularity + "; Action: " + mAction
                + super.toString() + "; recordCount: " + getRecordCount();
    }
}
