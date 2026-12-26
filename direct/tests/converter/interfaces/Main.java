import java.io.File;
import java.net.URL;
import java.net.URLClassLoader;
import java.util.ArrayList;
import java.util.Arrays;
import java.util.Collections;
import java.util.Comparator;
import java.util.List;
import java.util.Map;
import java.util.function.Function;
import java.util.function.Supplier;
import java.util.stream.Collectors;
import java.util.stream.IntStream;
import java.util.stream.Stream;

public class Main {
    private interface Test {
        Object run() throws Exception;
    }

    private static void say(String what, Test test) {
        String text;
        try {
            text = String.valueOf(test.run());
        } catch (Throwable e) {  // the other tests still run
            text = e.toString();
        }
        System.out.println("= " + what + ": " + text);
    }

    public static void main(String[] arguments) {
        final People.Person person = new People.Person("person"), child = new People.Child("child");
        say("static", () -> Greeter.named("someone").greet());
        say("static, private", () -> Greeter.parts(Greeter.FIRST, person));
        say("private, lambda", () -> Greeter.FIRST.later());
        say("super", () -> person.greet() + person.goodbye());
        say("super, inherited", () -> person.shout() + child.shout());
        say("super, through the superclass", () -> child.later() + child.greet());
        say("list", () -> People.all(List.of(person, child, Greeter.FIRST)));

        say("JDK, static", () -> Map.entry(1, List.of("a", "b")) + " " + Stream.of(3, 1, 2).sorted(Comparator.reverseOrder()).collect(Collectors.toList())
                + IntStream.range(0, 4).sum() + Function.<String>identity().apply("identity"));
        say("JDK, static of a nested interface", () -> Collections.max(Map.of("a", 1, "b", 2).entrySet(), Map.Entry.comparingByValue()));
        say("JDK, comparators", () -> {
            final List<String> names = new ArrayList<>(Arrays.asList("bb", "a", "ccc", "dd"));
            final int first = arguments.length;  // so that the lambda is an object with a constructor
            names.sort(Comparator.comparing((String s) -> s.length() - first).thenComparing(Comparator.reverseOrder()));
            return names;
        });
        say("JDK, super", () -> {
            final People.Numbers numbers = new People.Numbers();
            numbers.sort(Comparator.naturalOrder());
            final People.Twice twice = new People.Twice();
            twice.andThen(twice).accept(7);
            final List<String> names = new ArrayList<>(List.of("a", "c", "b"));
            names.sort(new People.Backwards().reversed());
            return numbers.sorted + twice.text.toString() + names;
        });
        say("JDK, super that throws", () -> {
            try {
                new People.Backwards().remove();
                return "nothing";
            } catch (UnsupportedOperationException e) {
                return e.getMessage();
            }
        });
        if (arguments.length > 0)
            say("loaded later", () -> {
                try (URLClassLoader loader = new URLClassLoader(new URL[] {new File(arguments[0]).toURI().toURL()}, Main.class.getClassLoader())) {
                    return ((Supplier<?>) loader.loadClass("Plugin").getDeclaredConstructor().newInstance()).get();
                }
            });
    }
}
