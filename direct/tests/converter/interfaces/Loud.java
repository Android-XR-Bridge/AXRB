/** Inherits greet(), and has a greeting of its own. */
public interface Loud extends Greeter {
    default String shout() {
        return greet().toUpperCase(java.util.Locale.ROOT) + "!";
    }

    default String goodbye() {
        return "bye " + name();
    }
}
