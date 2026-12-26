import java.util.function.Supplier;

/** Static, private and default methods. */
public interface Greeter {
    Greeter FIRST = named("first");

    static Greeter named(String name) {
        return () -> name;
    }

    static int parts(Greeter... all) {
        int parts = 0;
        for (Greeter g : all) parts += length(g.name());
        return parts;
    }

    private static int length(String text) {
        return text.length();
    }

    String name();

    default String greet() {
        return decorated("Hello " + name());
    }

    default String later() {
        final Supplier<String> supplier = () -> decorated(name());  // its code is a private method
        return supplier.get();
    }

    private String decorated(String text) {
        return "<" + text + ">";
    }
}
