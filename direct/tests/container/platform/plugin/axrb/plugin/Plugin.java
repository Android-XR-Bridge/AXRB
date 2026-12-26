package axrb.plugin;

import axrb.test.platform.Named;
import java.util.function.Supplier;

/** Not in the app: loaded from its assets while it runs. */
public class Plugin implements Named, Supplier<String> {
    @Override
    public String get() {
        return android.os.Build.VERSION.SDK_INT >= 29 ? Named.from("plugin") + ", not " + origin() : "?";
    }

    @Override
    public String origin() {
        return Named.super.origin();
    }
}
