package com.axrb.runtime;

import java.util.Collections;
import java.util.HashMap;
import java.util.Map;

/** System.getenv for apps: the environment that android.system.Os and native code have. Java's own is that of the PC. */
public final class GuestEnvironment {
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
}
