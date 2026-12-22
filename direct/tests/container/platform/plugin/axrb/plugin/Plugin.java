package axrb.plugin;

import java.util.function.Supplier;

/** Not in the app: loaded from its assets while it runs. */
public class Plugin implements Supplier<String> {
    @Override
    public String get() {
        return android.os.Build.VERSION.SDK_INT >= 29 ? "from the plugin" : "?";
    }
}
