import java.util.function.Supplier;

/** Code that the app loads later, and that uses the app's interfaces. */
public class Plugin implements Loud, Supplier<String> {
    @Override
    public String name() {
        return "plugin";
    }

    @Override
    public String greet() {
        return Loud.super.greet() + Greeter.parts(this, Greeter.named("x"));
    }

    @Override
    public String get() {
        return greet() + shout();
    }
}
