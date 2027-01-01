package android.os;

import android.os.strictmode.Violation;
import java.util.concurrent.Executor;

/**
 * Policies are recorded per thread (ThreadPolicy) and per process (VmPolicy)
 * and can be read back, but nothing is detected or enforced.
 */
public final class StrictMode {
    // Detect bits.
    private static final int DETECT_DISK_WRITE = 1 << 0;
    private static final int DETECT_DISK_READ = 1 << 1;
    private static final int DETECT_NETWORK = 1 << 2;
    private static final int DETECT_CUSTOM = 1 << 3;
    private static final int DETECT_RESOURCE_MISMATCH = 1 << 4;
    private static final int DETECT_UNBUFFERED_IO = 1 << 5;
    private static final int DETECT_EXPLICIT_GC = 1 << 6;
    private static final int THREAD_DETECT_ALL = DETECT_DISK_WRITE | DETECT_DISK_READ | DETECT_NETWORK
            | DETECT_CUSTOM | DETECT_RESOURCE_MISMATCH | DETECT_UNBUFFERED_IO;

    private static final int DETECT_VM_CURSOR_LEAKS = 1 << 0;
    private static final int DETECT_VM_CLOSABLE_LEAKS = 1 << 1;
    private static final int DETECT_VM_ACTIVITY_LEAKS = 1 << 2;
    private static final int DETECT_VM_REGISTRATION_LEAKS = 1 << 3;
    private static final int DETECT_VM_FILE_URI_EXPOSURE = 1 << 4;
    private static final int DETECT_VM_CLEARTEXT_NETWORK = 1 << 5;
    private static final int DETECT_VM_CONTENT_URI_WITHOUT_PERMISSION = 1 << 6;
    private static final int DETECT_VM_UNTAGGED_SOCKET = 1 << 7;
    private static final int DETECT_VM_NON_SDK_API_USAGE = 1 << 8;
    private static final int DETECT_VM_CREDENTIAL_PROTECTED_WHILE_LOCKED = 1 << 9;
    private static final int DETECT_VM_IMPLICIT_DIRECT_BOOT = 1 << 10;
    private static final int DETECT_VM_INCORRECT_CONTEXT_USE = 1 << 11;
    private static final int DETECT_VM_UNSAFE_INTENT_LAUNCH = 1 << 12;
    private static final int VM_DETECT_ALL = (1 << 13) - 1;

    // Penalty bits.
    private static final int PENALTY_LOG = 1 << 0;
    private static final int PENALTY_DIALOG = 1 << 1;
    private static final int PENALTY_DEATH = 1 << 2;
    private static final int PENALTY_FLASH = 1 << 3;
    private static final int PENALTY_DROPBOX = 1 << 4;
    private static final int PENALTY_DEATH_ON_NETWORK = 1 << 5;
    private static final int PENALTY_DEATH_ON_CLEARTEXT_NETWORK = 1 << 6;
    private static final int PENALTY_DEATH_ON_FILE_URI_EXPOSURE = 1 << 7;

    private static final ThreadLocal<ThreadPolicy> sThreadPolicy = new ThreadLocal<ThreadPolicy>() {
        @Override
        protected ThreadPolicy initialValue() {
            return ThreadPolicy.LAX;
        }
    };
    private static volatile VmPolicy sVmPolicy = VmPolicy.LAX;

    private StrictMode() {}

    public interface OnThreadViolationListener {
        void onThreadViolation(Violation v);
    }

    public interface OnVmViolationListener {
        void onVmViolation(Violation v);
    }

    public static void setThreadPolicy(ThreadPolicy policy) {
        sThreadPolicy.set(policy != null ? policy : ThreadPolicy.LAX);
    }

    public static ThreadPolicy getThreadPolicy() {
        return sThreadPolicy.get();
    }

    public static ThreadPolicy allowThreadDiskWrites() {
        ThreadPolicy old = getThreadPolicy();
        int mask = old.mDetect & ~(DETECT_DISK_WRITE | DETECT_DISK_READ);
        if (mask != old.mDetect) setThreadPolicy(new ThreadPolicy(mask, old.mPenalty, old.mListener, old.mExecutor));
        return old;
    }

    public static ThreadPolicy allowThreadDiskReads() {
        ThreadPolicy old = getThreadPolicy();
        int mask = old.mDetect & ~DETECT_DISK_READ;
        if (mask != old.mDetect) setThreadPolicy(new ThreadPolicy(mask, old.mPenalty, old.mListener, old.mExecutor));
        return old;
    }

    public static void setVmPolicy(VmPolicy policy) {
        sVmPolicy = policy != null ? policy : VmPolicy.LAX;
    }

    public static VmPolicy getVmPolicy() {
        return sVmPolicy;
    }

    public static void enableDefaults() {
        setThreadPolicy(new ThreadPolicy.Builder().detectAll().penaltyLog().build());
        setVmPolicy(new VmPolicy.Builder().detectAll().penaltyLog().build());
    }

    public static void noteSlowCall(String name) {}

    public static final class ThreadPolicy {
        public static final ThreadPolicy LAX = new ThreadPolicy(0, 0, null, null);

        final int mDetect;
        final int mPenalty;
        final OnThreadViolationListener mListener;
        final Executor mExecutor;

        private ThreadPolicy(int detect, int penalty, OnThreadViolationListener listener, Executor executor) {
            mDetect = detect;
            mPenalty = penalty;
            mListener = listener;
            mExecutor = executor;
        }

        @Override
        public String toString() {
            return "[StrictMode.ThreadPolicy; mask=" + mDetect + ", penalty=" + mPenalty + "]";
        }

        public static final class Builder {
            private int mDetect;
            private int mPenalty;
            private OnThreadViolationListener mListener;
            private Executor mExecutor;

            public Builder() {}

            public Builder(ThreadPolicy policy) {
                mDetect = policy.mDetect;
                mPenalty = policy.mPenalty;
                mListener = policy.mListener;
                mExecutor = policy.mExecutor;
            }

            private Builder enable(int bit) {
                mDetect |= bit;
                return this;
            }

            private Builder disable(int bit) {
                mDetect &= ~bit;
                return this;
            }

            private Builder penalty(int bit) {
                mPenalty |= bit;
                return this;
            }

            public Builder detectAll() {
                return enable(THREAD_DETECT_ALL);
            }

            public Builder permitAll() {
                return disable(THREAD_DETECT_ALL);
            }

            public Builder detectNetwork() {
                return enable(DETECT_NETWORK);
            }

            public Builder permitNetwork() {
                return disable(DETECT_NETWORK);
            }

            public Builder detectDiskReads() {
                return enable(DETECT_DISK_READ);
            }

            public Builder permitDiskReads() {
                return disable(DETECT_DISK_READ);
            }

            public Builder detectDiskWrites() {
                return enable(DETECT_DISK_WRITE);
            }

            public Builder permitDiskWrites() {
                return disable(DETECT_DISK_WRITE);
            }

            public Builder detectCustomSlowCalls() {
                return enable(DETECT_CUSTOM);
            }

            public Builder permitCustomSlowCalls() {
                return disable(DETECT_CUSTOM);
            }

            public Builder detectResourceMismatches() {
                return enable(DETECT_RESOURCE_MISMATCH);
            }

            public Builder permitResourceMismatches() {
                return disable(DETECT_RESOURCE_MISMATCH);
            }

            public Builder detectUnbufferedIo() {
                return enable(DETECT_UNBUFFERED_IO);
            }

            public Builder permitUnbufferedIo() {
                return disable(DETECT_UNBUFFERED_IO);
            }

            public Builder detectExplicitGc() {
                return enable(DETECT_EXPLICIT_GC);
            }

            public Builder permitExplicitGc() {
                return disable(DETECT_EXPLICIT_GC);
            }

            public Builder penaltyDialog() {
                return penalty(PENALTY_DIALOG);
            }

            public Builder penaltyDeath() {
                return penalty(PENALTY_DEATH);
            }

            public Builder penaltyDeathOnNetwork() {
                return penalty(PENALTY_DEATH_ON_NETWORK);
            }

            public Builder penaltyFlashScreen() {
                return penalty(PENALTY_FLASH);
            }

            public Builder penaltyLog() {
                return penalty(PENALTY_LOG);
            }

            public Builder penaltyDropBox() {
                return penalty(PENALTY_DROPBOX);
            }

            public Builder penaltyListener(Executor executor, OnThreadViolationListener listener) {
                if (executor == null) throw new NullPointerException("executor must not be null");
                mListener = listener;
                mExecutor = executor;
                return this;
            }

            public ThreadPolicy build() {
                // As on Android: detection without any penalty implies penaltyLog.
                int penalty = mPenalty;
                if (mListener == null && mDetect != 0 && penalty == 0) penalty = PENALTY_LOG;
                return new ThreadPolicy(mDetect, penalty, mListener, mExecutor);
            }
        }
    }

    public static final class VmPolicy {
        public static final VmPolicy LAX = new VmPolicy(0, 0, null, null);

        final int mDetect;
        final int mPenalty;
        final OnVmViolationListener mListener;
        final Executor mExecutor;

        private VmPolicy(int detect, int penalty, OnVmViolationListener listener, Executor executor) {
            mDetect = detect;
            mPenalty = penalty;
            mListener = listener;
            mExecutor = executor;
        }

        @Override
        public String toString() {
            return "[StrictMode.VmPolicy; mask=" + mDetect + ", penalty=" + mPenalty + "]";
        }

        public static final class Builder {
            private int mDetect;
            private int mPenalty;
            private OnVmViolationListener mListener;
            private Executor mExecutor;

            public Builder() {}

            public Builder(VmPolicy base) {
                mDetect = base.mDetect;
                mPenalty = base.mPenalty;
                mListener = base.mListener;
                mExecutor = base.mExecutor;
            }

            private Builder enable(int bit) {
                mDetect |= bit;
                return this;
            }

            private Builder penalty(int bit) {
                mPenalty |= bit;
                return this;
            }

            public Builder setClassInstanceLimit(Class klass, int instanceLimit) {
                if (klass == null) throw new NullPointerException("klass == null");
                return this;
            }

            public Builder detectAll() {
                return enable(VM_DETECT_ALL);
            }

            public Builder detectActivityLeaks() {
                return enable(DETECT_VM_ACTIVITY_LEAKS);
            }

            public Builder detectLeakedSqlLiteObjects() {
                return enable(DETECT_VM_CURSOR_LEAKS);
            }

            public Builder detectLeakedClosableObjects() {
                return enable(DETECT_VM_CLOSABLE_LEAKS);
            }

            public Builder detectLeakedRegistrationObjects() {
                return enable(DETECT_VM_REGISTRATION_LEAKS);
            }

            public Builder detectFileUriExposure() {
                return enable(DETECT_VM_FILE_URI_EXPOSURE);
            }

            public Builder detectCleartextNetwork() {
                return enable(DETECT_VM_CLEARTEXT_NETWORK);
            }

            public Builder detectContentUriWithoutPermission() {
                return enable(DETECT_VM_CONTENT_URI_WITHOUT_PERMISSION);
            }

            public Builder detectUntaggedSockets() {
                return enable(DETECT_VM_UNTAGGED_SOCKET);
            }

            public Builder detectNonSdkApiUsage() {
                return enable(DETECT_VM_NON_SDK_API_USAGE);
            }

            public Builder permitNonSdkApiUsage() {
                mDetect &= ~DETECT_VM_NON_SDK_API_USAGE;
                return this;
            }

            public Builder detectCredentialProtectedWhileLocked() {
                return enable(DETECT_VM_CREDENTIAL_PROTECTED_WHILE_LOCKED);
            }

            public Builder detectImplicitDirectBoot() {
                return enable(DETECT_VM_IMPLICIT_DIRECT_BOOT);
            }

            public Builder detectIncorrectContextUse() {
                return enable(DETECT_VM_INCORRECT_CONTEXT_USE);
            }

            public Builder detectUnsafeIntentLaunch() {
                return enable(DETECT_VM_UNSAFE_INTENT_LAUNCH);
            }

            public Builder permitUnsafeIntentLaunch() {
                mDetect &= ~DETECT_VM_UNSAFE_INTENT_LAUNCH;
                return this;
            }

            public Builder penaltyDeath() {
                return penalty(PENALTY_DEATH);
            }

            public Builder penaltyDeathOnCleartextNetwork() {
                return penalty(PENALTY_DEATH_ON_CLEARTEXT_NETWORK);
            }

            public Builder penaltyDeathOnFileUriExposure() {
                return penalty(PENALTY_DEATH_ON_FILE_URI_EXPOSURE);
            }

            public Builder penaltyLog() {
                return penalty(PENALTY_LOG);
            }

            public Builder penaltyDropBox() {
                return penalty(PENALTY_DROPBOX);
            }

            public Builder penaltyListener(Executor executor, OnVmViolationListener listener) {
                if (executor == null) throw new NullPointerException("executor must not be null");
                mListener = listener;
                mExecutor = executor;
                return this;
            }

            public VmPolicy build() {
                int penalty = mPenalty;
                if (mListener == null && mDetect != 0 && penalty == 0) penalty = PENALTY_LOG;
                return new VmPolicy(mDetect, penalty, mListener, mExecutor);
            }
        }
    }
}
