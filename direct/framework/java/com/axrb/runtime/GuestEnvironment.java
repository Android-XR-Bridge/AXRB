package com.axrb.runtime;

import java.io.File;
import java.io.IOException;
import java.util.Collections;
import java.util.HashMap;
import java.util.Map;
import java.util.Set;
import java.util.WeakHashMap;

/** System.getenv for apps: the environment that android.system.Os and native code have. Java's own is that of the PC. */
public final class GuestEnvironment {
    /** The builders whose environment an app has asked for. */
    private static final Set<ProcessBuilder> asked = Collections.synchronizedSet(Collections.newSetFromMap(new WeakHashMap<>()));

    private GuestEnvironment() {}

    public static String getenv(String name) {
        if (name == null) throw new NullPointerException("name == null");
        return OsHost.getenv(name);
    }

    /** As it is now: Android keeps no copy. The first of two entries with the same name counts, as for native code. */
    public static Map<String, String> getenv() {
        final Map<String, String> out = new HashMap<>();
        for (final String entry : OsHost.environ()) {
            final int end = entry.indexOf('=');
            if (end >= 0) out.putIfAbsent(entry.substring(0, end), entry.substring(end + 1));
        }
        return Collections.unmodifiableMap(out);
    }

    /** ProcessBuilder.environment: at first a copy of the app's, which the app may change for the program it starts. */
    public static Map<String, String> environment(ProcessBuilder builder) {
        final Map<String, String> out = builder.environment();
        if (asked.add(builder)) {
            out.clear();
            out.putAll(getenv());
        }
        return out;
    }

    public static Process start(ProcessBuilder builder) throws IOException {
        environment(builder);
        return builder.start();
    }

    // Runtime.exec: without variables of its own a program gets the app's.

    public static Process exec(Runtime runtime, String command) throws IOException {
        return exec(runtime, command, null, null);
    }

    public static Process exec(Runtime runtime, String[] command) throws IOException {
        return exec(runtime, command, null, null);
    }

    public static Process exec(Runtime runtime, String command, String[] variables) throws IOException {
        return exec(runtime, command, variables, null);
    }

    public static Process exec(Runtime runtime, String[] command, String[] variables) throws IOException {
        return exec(runtime, command, variables, null);
    }

    public static Process exec(Runtime runtime, String command, String[] variables, File directory) throws IOException {
        return runtime.exec(command, variables != null ? variables : OsHost.environ(), directory);
    }

    public static Process exec(Runtime runtime, String[] command, String[] variables, File directory) throws IOException {
        return runtime.exec(command, variables != null ? variables : OsHost.environ(), directory);
    }
}
