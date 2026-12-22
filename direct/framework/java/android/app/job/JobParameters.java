package android.app.job;

import android.net.Network;
import android.net.Uri;
import android.os.Bundle;
import android.os.Parcel;
import android.os.Parcelable;
import android.os.PersistableBundle;

public class JobParameters implements Parcelable {
    public static final int STOP_REASON_UNDEFINED = 0;
    public static final int STOP_REASON_CANCELLED_BY_APP = 1;
    public static final int STOP_REASON_PREEMPT = 2;
    public static final int STOP_REASON_TIMEOUT = 3;
    public static final int STOP_REASON_DEVICE_STATE = 4;
    public static final int STOP_REASON_CONSTRAINT_BATTERY_NOT_LOW = 5;
    public static final int STOP_REASON_CONSTRAINT_CHARGING = 6;
    public static final int STOP_REASON_CONSTRAINT_CONNECTIVITY = 7;
    public static final int STOP_REASON_CONSTRAINT_DEVICE_IDLE = 8;
    public static final int STOP_REASON_CONSTRAINT_STORAGE_NOT_LOW = 9;
    public static final int STOP_REASON_QUOTA = 10;
    public static final int STOP_REASON_BACKGROUND_RESTRICTION = 11;
    public static final int STOP_REASON_APP_STANDBY = 12;
    public static final int STOP_REASON_USER = 13;
    public static final int STOP_REASON_SYSTEM_PROCESSING = 14;

    public static final Parcelable.Creator<JobParameters> CREATOR = new Parcelable.Creator<JobParameters>() {
        public JobParameters createFromParcel(Parcel in) {
            JobInfo job = in.readParcelable(JobInfo.class.getClassLoader());
            JobParameters p = new JobParameters(job, in.readBoolean(), null);
            p.mStopReason = in.readInt();
            return p;
        }

        public JobParameters[] newArray(int size) {
            return new JobParameters[size];
        }
    };

    final JobInfo mJob;
    private final boolean mOverrideDeadlineExpired;
    private final Network mNetwork;
    volatile int mStopReason = STOP_REASON_UNDEFINED;
    volatile boolean mFinished;

    JobParameters(JobInfo job, boolean overrideDeadlineExpired, Network network) {
        mJob = job;
        mOverrideDeadlineExpired = overrideDeadlineExpired;
        mNetwork = network;
    }

    public int getJobId() {
        return mJob.getId();
    }

    public PersistableBundle getExtras() {
        return mJob.getExtras();
    }

    public Bundle getTransientExtras() {
        return mJob.getTransientExtras();
    }

    public boolean isOverrideDeadlineExpired() {
        return mOverrideDeadlineExpired;
    }

    public boolean isExpeditedJob() {
        return mJob.isExpedited();
    }

    public Uri[] getTriggeredContentUris() {
        return null;
    }

    public String[] getTriggeredContentAuthorities() {
        return null;
    }

    public Network getNetwork() {
        return mNetwork;
    }

    public int getStopReason() {
        return mStopReason;
    }

    public int describeContents() {
        return 0;
    }

    public void writeToParcel(Parcel dest, int flags) {
        dest.writeParcelable(mJob, flags);
        dest.writeBoolean(mOverrideDeadlineExpired);
        dest.writeInt(mStopReason);
    }
}
