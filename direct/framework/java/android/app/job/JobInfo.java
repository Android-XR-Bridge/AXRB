package android.app.job;

import android.content.ComponentName;
import android.net.NetworkRequest;
import android.os.Bundle;
import android.os.Parcel;
import android.os.Parcelable;
import android.os.PersistableBundle;

public class JobInfo implements Parcelable {
    public static final int NETWORK_TYPE_NONE = 0;
    public static final int NETWORK_TYPE_ANY = 1;
    public static final int NETWORK_TYPE_UNMETERED = 2;
    public static final int NETWORK_TYPE_NOT_ROAMING = 3;
    public static final int NETWORK_TYPE_CELLULAR = 4;
    @Deprecated
    public static final int NETWORK_TYPE_METERED = NETWORK_TYPE_CELLULAR;

    public static final int NETWORK_BYTES_UNKNOWN = -1;

    public static final long DEFAULT_INITIAL_BACKOFF_MILLIS = 30000L;
    public static final long MAX_BACKOFF_DELAY_MILLIS = 5 * 60 * 60 * 1000L;

    public static final int BACKOFF_POLICY_LINEAR = 0;
    public static final int BACKOFF_POLICY_EXPONENTIAL = 1;

    private static final long MIN_PERIOD_MILLIS = 15 * 60 * 1000L;
    private static final long MIN_FLEX_MILLIS = 5 * 60 * 1000L;
    private static final long MIN_BACKOFF_MILLIS = 10 * 1000L;

    public static final Parcelable.Creator<JobInfo> CREATOR = new Parcelable.Creator<JobInfo>() {
        public JobInfo createFromParcel(Parcel in) {
            Builder b = new Builder(in.readInt(), new ComponentName(in.readString(), in.readString()));
            JobInfo j = new JobInfo(b);
            j.extras = in.readParcelable(PersistableBundle.class.getClassLoader());
            j.transientExtras = in.readBundle();
            j.networkType = in.readInt();
            j.downloadBytes = in.readLong();
            j.uploadBytes = in.readLong();
            j.requiresCharging = in.readBoolean();
            j.requiresBatteryNotLow = in.readBoolean();
            j.requiresDeviceIdle = in.readBoolean();
            j.requiresStorageNotLow = in.readBoolean();
            j.minLatencyMillis = in.readLong();
            j.maxExecutionDelayMillis = in.readLong();
            j.isPeriodic = in.readBoolean();
            j.isPersisted = in.readBoolean();
            j.intervalMillis = in.readLong();
            j.flexMillis = in.readLong();
            j.initialBackoffMillis = in.readLong();
            j.backoffPolicy = in.readInt();
            j.importantWhileForeground = in.readBoolean();
            j.prefetch = in.readBoolean();
            j.expedited = in.readBoolean();
            return j;
        }

        public JobInfo[] newArray(int size) {
            return new JobInfo[size];
        }
    };

    private final int jobId;
    private final ComponentName service;
    private PersistableBundle extras;
    private Bundle transientExtras;
    private int networkType;
    private NetworkRequest networkRequest;
    private long downloadBytes;
    private long uploadBytes;
    private boolean requiresCharging;
    private boolean requiresBatteryNotLow;
    private boolean requiresDeviceIdle;
    private boolean requiresStorageNotLow;
    private long minLatencyMillis;
    private long maxExecutionDelayMillis;
    private boolean isPeriodic;
    private boolean isPersisted;
    private long intervalMillis;
    private long flexMillis;
    private long initialBackoffMillis;
    private int backoffPolicy;
    private boolean importantWhileForeground;
    private boolean prefetch;
    private boolean expedited;

    private JobInfo(Builder b) {
        jobId = b.mJobId;
        service = b.mJobService;
        extras = b.mExtras;
        transientExtras = b.mTransientExtras;
        networkType = b.mNetworkType;
        networkRequest = b.mNetworkRequest;
        downloadBytes = b.mDownloadBytes;
        uploadBytes = b.mUploadBytes;
        requiresCharging = b.mRequiresCharging;
        requiresBatteryNotLow = b.mRequiresBatteryNotLow;
        requiresDeviceIdle = b.mRequiresDeviceIdle;
        requiresStorageNotLow = b.mRequiresStorageNotLow;
        minLatencyMillis = b.mMinLatencyMillis;
        maxExecutionDelayMillis = b.mMaxExecutionDelayMillis;
        isPeriodic = b.mIsPeriodic;
        isPersisted = b.mIsPersisted;
        intervalMillis = b.mIntervalMillis;
        flexMillis = b.mFlexMillis;
        initialBackoffMillis = b.mInitialBackoffMillis;
        backoffPolicy = b.mBackoffPolicy;
        importantWhileForeground = b.mImportantWhileForeground;
        prefetch = b.mPrefetch;
        expedited = b.mExpedited;
    }

    public static final long getMinPeriodMillis() {
        return MIN_PERIOD_MILLIS;
    }

    public static final long getMinFlexMillis() {
        return MIN_FLEX_MILLIS;
    }

    public int getId() {
        return jobId;
    }

    public PersistableBundle getExtras() {
        return extras;
    }

    public Bundle getTransientExtras() {
        return transientExtras;
    }

    public ComponentName getService() {
        return service;
    }

    public boolean isRequireCharging() {
        return requiresCharging;
    }

    public boolean isRequireBatteryNotLow() {
        return requiresBatteryNotLow;
    }

    public boolean isRequireDeviceIdle() {
        return requiresDeviceIdle;
    }

    public boolean isRequireStorageNotLow() {
        return requiresStorageNotLow;
    }

    @Deprecated
    public int getNetworkType() {
        return networkType;
    }

    public NetworkRequest getRequiredNetwork() {
        return networkRequest;
    }

    public long getEstimatedNetworkDownloadBytes() {
        return downloadBytes;
    }

    public long getEstimatedNetworkUploadBytes() {
        return uploadBytes;
    }

    public long getMinLatencyMillis() {
        return minLatencyMillis;
    }

    public long getMaxExecutionDelayMillis() {
        return maxExecutionDelayMillis;
    }

    public boolean isPeriodic() {
        return isPeriodic;
    }

    public boolean isPersisted() {
        return isPersisted;
    }

    public long getIntervalMillis() {
        return intervalMillis;
    }

    public long getFlexMillis() {
        return flexMillis;
    }

    public long getInitialBackoffMillis() {
        return initialBackoffMillis;
    }

    public int getBackoffPolicy() {
        return backoffPolicy;
    }

    public boolean isImportantWhileForeground() {
        return importantWhileForeground;
    }

    public boolean isPrefetch() {
        return prefetch;
    }

    public boolean isExpedited() {
        return expedited;
    }

    public long getTriggerContentUpdateDelay() {
        return -1;
    }

    public long getTriggerContentMaxDelay() {
        return -1;
    }

    public int describeContents() {
        return 0;
    }

    public void writeToParcel(Parcel out, int flags) {
        out.writeInt(jobId);
        out.writeString(service.getPackageName());
        out.writeString(service.getClassName());
        out.writeParcelable(extras, flags);
        out.writeBundle(transientExtras);
        out.writeInt(networkType);
        out.writeLong(downloadBytes);
        out.writeLong(uploadBytes);
        out.writeBoolean(requiresCharging);
        out.writeBoolean(requiresBatteryNotLow);
        out.writeBoolean(requiresDeviceIdle);
        out.writeBoolean(requiresStorageNotLow);
        out.writeLong(minLatencyMillis);
        out.writeLong(maxExecutionDelayMillis);
        out.writeBoolean(isPeriodic);
        out.writeBoolean(isPersisted);
        out.writeLong(intervalMillis);
        out.writeLong(flexMillis);
        out.writeLong(initialBackoffMillis);
        out.writeInt(backoffPolicy);
        out.writeBoolean(importantWhileForeground);
        out.writeBoolean(prefetch);
        out.writeBoolean(expedited);
    }

    @Override
    public String toString() {
        return "(job:" + jobId + "/" + service.flattenToShortString() + ")";
    }

    public static final class Builder {
        private final int mJobId;
        private final ComponentName mJobService;
        private PersistableBundle mExtras = PersistableBundle.EMPTY;
        private Bundle mTransientExtras = Bundle.EMPTY;
        private int mNetworkType = NETWORK_TYPE_NONE;
        private NetworkRequest mNetworkRequest;
        private long mDownloadBytes = NETWORK_BYTES_UNKNOWN;
        private long mUploadBytes = NETWORK_BYTES_UNKNOWN;
        private boolean mRequiresCharging;
        private boolean mRequiresBatteryNotLow;
        private boolean mRequiresDeviceIdle;
        private boolean mRequiresStorageNotLow;
        private long mMinLatencyMillis;
        private long mMaxExecutionDelayMillis;
        private boolean mHasEarlyConstraint;
        private boolean mHasLateConstraint;
        private boolean mIsPeriodic;
        private boolean mIsPersisted;
        private long mIntervalMillis;
        private long mFlexMillis;
        private long mInitialBackoffMillis = DEFAULT_INITIAL_BACKOFF_MILLIS;
        private int mBackoffPolicy = BACKOFF_POLICY_EXPONENTIAL;
        private boolean mBackoffPolicySet;
        private boolean mImportantWhileForeground;
        private boolean mPrefetch;
        private boolean mExpedited;

        public Builder(int jobId, ComponentName jobService) {
            mJobId = jobId;
            mJobService = jobService;
        }

        public Builder setExtras(PersistableBundle extras) {
            mExtras = extras;
            return this;
        }

        public Builder setTransientExtras(Bundle extras) {
            mTransientExtras = extras;
            return this;
        }

        public Builder setRequiredNetworkType(int networkType) {
            mNetworkType = networkType;
            mNetworkRequest = networkType != NETWORK_TYPE_NONE ? new NetworkRequest.Builder().build() : null;
            return this;
        }

        public Builder setRequiredNetwork(NetworkRequest networkRequest) {
            mNetworkRequest = networkRequest;
            mNetworkType = networkRequest != null ? NETWORK_TYPE_ANY : NETWORK_TYPE_NONE;
            return this;
        }

        public Builder setEstimatedNetworkBytes(long downloadBytes, long uploadBytes) {
            mDownloadBytes = downloadBytes;
            mUploadBytes = uploadBytes;
            return this;
        }

        public Builder setRequiresCharging(boolean requiresCharging) {
            mRequiresCharging = requiresCharging;
            return this;
        }

        public Builder setRequiresBatteryNotLow(boolean batteryNotLow) {
            mRequiresBatteryNotLow = batteryNotLow;
            return this;
        }

        public Builder setRequiresDeviceIdle(boolean requiresDeviceIdle) {
            mRequiresDeviceIdle = requiresDeviceIdle;
            return this;
        }

        public Builder setRequiresStorageNotLow(boolean storageNotLow) {
            mRequiresStorageNotLow = storageNotLow;
            return this;
        }

        public Builder setPeriodic(long intervalMillis) {
            return setPeriodic(intervalMillis, intervalMillis);
        }

        public Builder setPeriodic(long intervalMillis, long flexMillis) {
            long interval = Math.max(intervalMillis, MIN_PERIOD_MILLIS);
            long minFlex = Math.max(interval * 5 / 100, MIN_FLEX_MILLIS);
            mIsPeriodic = true;
            mIntervalMillis = interval;
            mFlexMillis = Math.min(Math.max(flexMillis, minFlex), interval);
            mHasEarlyConstraint = mHasLateConstraint = true;
            return this;
        }

        public Builder setMinimumLatency(long minLatencyMillis) {
            mMinLatencyMillis = minLatencyMillis;
            mHasEarlyConstraint = true;
            return this;
        }

        public Builder setOverrideDeadline(long maxExecutionDelayMillis) {
            mMaxExecutionDelayMillis = maxExecutionDelayMillis;
            mHasLateConstraint = true;
            return this;
        }

        public Builder setBackoffCriteria(long initialBackoffMillis, int backoffPolicy) {
            mInitialBackoffMillis = Math.min(Math.max(initialBackoffMillis, MIN_BACKOFF_MILLIS),
                    MAX_BACKOFF_DELAY_MILLIS);
            mBackoffPolicy = backoffPolicy;
            mBackoffPolicySet = true;
            return this;
        }

        public Builder setImportantWhileForeground(boolean importantWhileForeground) {
            mImportantWhileForeground = importantWhileForeground;
            return this;
        }

        public Builder setPrefetch(boolean prefetch) {
            mPrefetch = prefetch;
            return this;
        }

        public Builder setExpedited(boolean expedited) {
            mExpedited = expedited;
            return this;
        }

        public Builder setPersisted(boolean isPersisted) {
            mIsPersisted = isPersisted;
            return this;
        }

        public Builder setTriggerContentUpdateDelay(long durationMs) {
            return this;
        }

        public Builder setTriggerContentMaxDelay(long durationMs) {
            return this;
        }

        public JobInfo build() {
            if (mJobService == null) throw new NullPointerException("jobService == null");
            if (!mExpedited && !mHasEarlyConstraint && !mHasLateConstraint && !mRequiresCharging && !mRequiresBatteryNotLow
                    && !mRequiresDeviceIdle && !mRequiresStorageNotLow && mNetworkType == NETWORK_TYPE_NONE) {
                throw new IllegalArgumentException("You're trying to build a job with no constraints, "
                        + "this is not allowed.");
            }
            if (mIsPeriodic && (mMinLatencyMillis != 0 || mMaxExecutionDelayMillis != 0)) {
                throw new IllegalArgumentException("A periodic job cannot have a minimum latency or override deadline.");
            }
            if (mIsPersisted && mTransientExtras != null && !mTransientExtras.isEmpty()) {
                throw new IllegalArgumentException("Can't call setTransientExtras() on a persisted job");
            }
            if (mBackoffPolicySet && mRequiresDeviceIdle) {
                throw new IllegalArgumentException("An idle mode job will not respect any back-off policy, "
                        + "so calling setBackoffCriteria with setRequiresDeviceIdle is an error.");
            }
            if (mExpedited && (mIsPeriodic || mHasEarlyConstraint || mRequiresCharging || mRequiresDeviceIdle
                    || mRequiresBatteryNotLow)) {
                throw new IllegalArgumentException("An expedited job cannot be periodic, delayed, or require "
                        + "charging, idle or battery not low.");
            }
            return new JobInfo(this);
        }
    }
}
