package com.axrb.runtime;

import java.lang.ref.Cleaner;
import java.util.concurrent.atomic.AtomicLong;
import java.util.function.LongConsumer;

/**
 * Frees native memory with the Java object that owns it
 * (libcore.util.NativeAllocationRegistry on Android). The collector sees only
 * the small Java object, so it is asked to run once much native memory was
 * allocated since the last time.
 */
public final class NativeCleaner {
    private static final long MIN_GC_BYTES = 256L << 20;
    private static final Cleaner CLEANER = Cleaner.create();
    private static final AtomicLong sLive = new AtomicLong();
    private static final AtomicLong sNextGc = new AtomicLong(MIN_GC_BYTES);

    private NativeCleaner() {}

    /** Runs free(pointer) when owner is unreachable, or earlier on Cleanable.clean(). */
    public static Cleaner.Cleanable register(Object owner, long pointer, long bytes, LongConsumer free) {
        long live = sLive.addAndGet(bytes);
        long limit = sNextGc.get();
        // Again when as much more is live as now, so that a program that needs
        // it all is not collected over and over.
        if (live > limit && sNextGc.compareAndSet(limit, Math.max(MIN_GC_BYTES, live * 2))) System.gc();
        return CLEANER.register(owner, () -> {
            free.accept(pointer);
            if (sLive.addAndGet(-bytes) * 4 < sNextGc.get()) {
                sNextGc.updateAndGet(next -> Math.max(MIN_GC_BYTES, next / 2));
            }
        });
    }
}
