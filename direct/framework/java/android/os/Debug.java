package android.os;

public final class Debug {
    private Debug() {}

    public static class MemoryInfo {
        public int dalvikPss;
        public int dalvikPrivateDirty;
        public int dalvikSharedDirty;
        public int nativePss;
        public int nativePrivateDirty;
        public int nativeSharedDirty;
        public int otherPss;
        public int otherPrivateDirty;
        public int otherSharedDirty;

        public MemoryInfo() {}

        /** The summary keys of dumpsys meminfo, in kilobytes. */
        public java.util.Map<String, String> getMemoryStats() {
            java.util.HashMap<String, String> stats = new java.util.HashMap<String, String>();
            stats.put("summary.java-heap", Integer.toString(dalvikPrivateDirty));
            stats.put("summary.native-heap", Integer.toString(nativePrivateDirty));
            stats.put("summary.code", "0");
            stats.put("summary.stack", "0");
            stats.put("summary.graphics", "0");
            stats.put("summary.private-other", Integer.toString(otherPrivateDirty));
            stats.put("summary.system", "0");
            stats.put("summary.total-pss", Integer.toString(getTotalPss()));
            stats.put("summary.total-swap", "0");
            return stats;
        }

        public int getTotalPss() {
            return dalvikPss + nativePss + otherPss;
        }

        public int getTotalPrivateDirty() {
            return dalvikPrivateDirty + nativePrivateDirty + otherPrivateDirty;
        }

        public int getTotalSharedDirty() {
            return dalvikSharedDirty + nativeSharedDirty + otherSharedDirty;
        }

        public String getMemoryStat(String statName) {
            return getMemoryStats().get(statName);
        }
    }

    /** The process's physical memory in bytes: VmRSS in /proc/self/status. */
    private static native long nativeResidentMemory();

    private static long javaMemory() {
        return Runtime.getRuntime().totalMemory() - Runtime.getRuntime().freeMemory();
    }

    /** What is not the Java heap's. The native heap cannot be told apart from the rest of it. */
    private static long nativeMemory() {
        return Math.max(0, nativeResidentMemory() - javaMemory());
    }

    public static void getMemoryInfo(MemoryInfo memoryInfo) {
        // The process shares no memory with others.
        memoryInfo.dalvikPss = memoryInfo.dalvikPrivateDirty = (int) (javaMemory() / 1024);
        memoryInfo.nativePss = memoryInfo.nativePrivateDirty = (int) (nativeMemory() / 1024);
    }

    public static long getNativeHeapSize() {
        return nativeMemory();
    }

    public static long getNativeHeapAllocatedSize() {
        return nativeMemory();
    }

    public static long getNativeHeapFreeSize() {
        return 0;
    }

    public static long getPss() {
        return nativeResidentMemory() / 1024;
    }

    public static boolean isDebuggerConnected() {
        return false;
    }

    public static boolean waitingForDebugger() {
        return false;
    }

    public static void waitForDebugger() {}

    public static long threadCpuTimeNanos() {
        return System.nanoTime();
    }
}
