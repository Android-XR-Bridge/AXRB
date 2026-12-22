package com.axrb.runtime;

/** The system calls and the environment of the game's native code (src/hle/os_natives.cpp). */
public final class OsHost {
    private OsHost() {}

    /**
     * A Linux system call by its arm64 number. An argument is a number, a String
     * (passed as a C string) or a byte[] (memory the call may read and write).
     * Returns the result, or -errno.
     */
    public static native long call(int number, Object... arguments);

    public static native String getenv(String name);

    /** Removes the variable without a value. 0 or -errno. */
    public static native int setenv(String name, String value, boolean overwrite);

    public static native String[] environ();

    public static native String strerror(int errno);

    public static native long sysconf(int name);
}
