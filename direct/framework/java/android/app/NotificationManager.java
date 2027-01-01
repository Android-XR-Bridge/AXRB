package android.app;

import android.content.Context;
import android.os.Bundle;
import android.util.Log;
import java.util.ArrayList;
import java.util.LinkedHashMap;
import java.util.List;

/**
 * Notifications are accepted, logged and kept as "active" until canceled, but
 * the runtime has no shade to show them in. Channels are stored per process.
 */
public class NotificationManager {
    private static final String TAG = "NotificationManager";

    public static final int IMPORTANCE_UNSPECIFIED = -1000;
    public static final int IMPORTANCE_NONE = 0;
    public static final int IMPORTANCE_MIN = 1;
    public static final int IMPORTANCE_LOW = 2;
    public static final int IMPORTANCE_DEFAULT = 3;
    public static final int IMPORTANCE_HIGH = 4;
    public static final int IMPORTANCE_MAX = 5;

    public static final int INTERRUPTION_FILTER_UNKNOWN = 0;
    public static final int INTERRUPTION_FILTER_ALL = 1;
    public static final int INTERRUPTION_FILTER_PRIORITY = 2;
    public static final int INTERRUPTION_FILTER_NONE = 3;
    public static final int INTERRUPTION_FILTER_ALARMS = 4;

    public static final int AUTOMATIC_RULE_STATUS_ENABLED = 1;
    public static final int AUTOMATIC_RULE_STATUS_DISABLED = 2;

    public static final String ACTION_APP_BLOCK_STATE_CHANGED = "android.app.action.APP_BLOCK_STATE_CHANGED";
    public static final String ACTION_NOTIFICATION_CHANNEL_BLOCK_STATE_CHANGED =
            "android.app.action.NOTIFICATION_CHANNEL_BLOCK_STATE_CHANGED";
    public static final String ACTION_NOTIFICATION_CHANNEL_GROUP_BLOCK_STATE_CHANGED =
            "android.app.action.NOTIFICATION_CHANNEL_GROUP_BLOCK_STATE_CHANGED";
    public static final String ACTION_INTERRUPTION_FILTER_CHANGED = "android.app.action.INTERRUPTION_FILTER_CHANGED";
    public static final String ACTION_NOTIFICATION_POLICY_CHANGED = "android.app.action.NOTIFICATION_POLICY_CHANGED";
    public static final String ACTION_NOTIFICATION_POLICY_ACCESS_GRANTED_CHANGED =
            "android.app.action.NOTIFICATION_POLICY_ACCESS_GRANTED_CHANGED";
    public static final String EXTRA_BLOCKED_STATE = "android.app.extra.BLOCKED_STATE";
    public static final String EXTRA_NOTIFICATION_CHANNEL_ID = "android.app.extra.NOTIFICATION_CHANNEL_ID";
    public static final String EXTRA_NOTIFICATION_CHANNEL_GROUP_ID = "android.app.extra.NOTIFICATION_CHANNEL_GROUP_ID";

    // Process-wide state shared by all NotificationManager instances.
    private static final LinkedHashMap<String, NotificationChannel> sChannels =
            new LinkedHashMap<String, NotificationChannel>();
    private static final LinkedHashMap<String, Notification> sActive = new LinkedHashMap<String, Notification>();

    private final Context mContext;

    public NotificationManager(Context context) {
        mContext = context;
    }

    private static String key(String tag, int id) {
        return (tag != null ? tag : "") + "|" + id;
    }

    public void notify(int id, Notification notification) {
        notify(null, id, notification);
    }

    public void notify(String tag, int id, Notification notification) {
        if (notification == null) throw new IllegalArgumentException("notification == null");
        Bundle extras = notification.extras;
        String channel = notification.getChannelId();
        boolean known;
        synchronized (sChannels) {
            known = channel != null && sChannels.containsKey(channel);
            sActive.put(key(tag, id), notification);
        }
        Log.i(TAG, "notification (not shown) id=" + id + (tag != null ? " tag=" + tag : "") + " channel=" + channel
                + (known ? "" : " (no such channel)")
                + " title=\"" + (extras != null ? extras.getCharSequence(Notification.EXTRA_TITLE) : null)
                + "\" text=\"" + (extras != null ? extras.getCharSequence(Notification.EXTRA_TEXT) : null) + "\"");
    }

    public void cancel(int id) {
        cancel(null, id);
    }

    public void cancel(String tag, int id) {
        synchronized (sChannels) {
            sActive.remove(key(tag, id));
        }
    }

    public void cancelAll() {
        synchronized (sChannels) {
            sActive.clear();
        }
    }

    public void createNotificationChannel(NotificationChannel channel) {
        if (channel == null) throw new NullPointerException("channel == null");
        synchronized (sChannels) {
            NotificationChannel existing = sChannels.get(channel.getId());
            if (existing != null) {
                // As on Android, re-creating only updates name, description and group (and may lower importance).
                existing.setName(channel.getName());
                existing.setDescription(channel.getDescription());
                if (channel.getGroup() != null) existing.setGroup(channel.getGroup());
                if (channel.getImportance() < existing.getImportance()) existing.setImportance(channel.getImportance());
            } else {
                sChannels.put(channel.getId(), channel);
            }
        }
    }

    public void createNotificationChannels(List<NotificationChannel> channels) {
        for (NotificationChannel c : channels) createNotificationChannel(c);
    }

    public NotificationChannel getNotificationChannel(String channelId) {
        synchronized (sChannels) {
            return sChannels.get(channelId);
        }
    }

    public NotificationChannel getNotificationChannel(String channelId, String conversationId) {
        return getNotificationChannel(channelId);
    }

    public List<NotificationChannel> getNotificationChannels() {
        synchronized (sChannels) {
            return new ArrayList<NotificationChannel>(sChannels.values());
        }
    }

    public void deleteNotificationChannel(String channelId) {
        synchronized (sChannels) {
            sChannels.remove(channelId);
        }
    }

    /** Notifications are delivered (logged), so posting them is not blocked. */
    public boolean areNotificationsEnabled() {
        return true;
    }

    public boolean areBubblesAllowed() {
        return false;
    }

    public boolean areNotificationsPaused() {
        return false;
    }

    public int getImportance() {
        return IMPORTANCE_DEFAULT;
    }

    public int getCurrentInterruptionFilter() {
        return INTERRUPTION_FILTER_ALL;
    }

    public void setInterruptionFilter(int interruptionFilter) {
        throw new SecurityException("Notification policy access denied");
    }

    public boolean isNotificationPolicyAccessGranted() {
        return false;
    }

    public boolean isNotificationListenerAccessGranted(android.content.ComponentName listener) {
        return false;
    }

    public boolean canNotifyAsPackage(String pkg) {
        return false;
    }

    public boolean shouldHideSilentStatusBarIcons() {
        return false;
    }

    public void setNotificationDelegate(String delegate) {}

    public String getNotificationDelegate() {
        return null;
    }
}
