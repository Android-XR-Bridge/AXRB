import java.io.ByteArrayInputStream;
import java.io.ByteArrayOutputStream;
import java.io.ObjectInputStream;
import java.io.ObjectOutputStream;
import java.util.ArrayList;
import java.util.Arrays;
import java.util.Comparator;
import java.util.EnumMap;
import java.util.List;
import java.util.TreeMap;
import java.util.function.Function;
import java.util.function.Supplier;

public class Main {
    private static final List<Object> MADE = new ArrayList<>();
    private static int calls;

    private static void say(String what, Object value) {
        System.out.println("= " + what + ": " + value);
        MADE.add(value);
    }

    /** What nothing can be concluded about at build time. */
    private static int number(String text) {
        ++calls;
        return Integer.parseInt(text);
    }

    private static String place(int fail) {
        if (fail == ++calls % 1000) throw new Shapes.Failure("no place", new Shapes.Failure("cause", null));
        return "place " + calls % 1000;
    }

    public static void main(String[] arguments) throws Exception {
        final int two = number("2");
        calls = 0;
        say("abstract superclass", new Shapes.Circle());
        say("argument", new Shapes.Square("here"));
        say("two levels", new Shapes.Tile("there"));
        say("three levels", new Shapes.RedTile("everywhere"));
        for (int i = 0; i < two; ++i) say("own code " + i, new Shapes.Counted());
        final Shapes.Numbers more = new Shapes.MoreNumbers(1L << 40, two, two / 3.0, "d", 0.5f);
        say("wide arguments", more.text);
        say("numbers", Shapes.Shape.made);

        // Code between the object and its constructor: other objects, branches, exceptions, loops.
        say("nested", Arrays.asList(new Shapes.Square(new Shapes.Tile(new Shapes.Circle().toString()).toString()), new Shapes.Circle()));
        for (int i = 0; i < 3; ++i) say("branch " + i, new Shapes.Square(i == 0 ? place(0) : i == 1 ? new Shapes.Tile("1").toString() : new Shapes.RedTile(place(0)).at));
        for (int i = 0; i < 2; ++i) {
            final Shapes.Shape shape = i == two - 1 ? new Shapes.Circle() : new Shapes.Tile("either");
            say("either " + i, shape);
        }
        for (int i = 0; i < 4; ++i) {
            Shapes.Shape shape = null;
            calls = i;
            try {
                shape = new Shapes.Square(place(2) + new Shapes.Tile(place(4)));
                shape = new Shapes.RedTile(place(6));
            } catch (Shapes.Failure e) {
                say("exception " + i, e.getMessage() + " " + e.getCause().getClass().getName() + " " + shape);
            } finally {
                say("finally " + i, shape);
            }
        }
        say("switch", made(two) + ", " + made(two - 1) + ", " + made(two + 1));

        final Shapes.Names names = new Shapes.Names(two);
        names.add("b");
        names.add("a");
        names.sort(new Comparator<String>() {
            @Override
            public int compare(String a, String b) {
                return a.compareTo(b);
            }
        });
        say("list", names + " " + names.getClass().getName());
        final Shapes.Cache cache = new Shapes.Cache();
        for (String s : new String[] {"a", "b", "a", "c"}) cache.merge(s, 1, Integer::sum);
        say("cache", cache);
        final Object held = new Object();
        say("reference", new Shapes.Reference(held).get() == held);
        final Shapes.Local local = new Shapes.Local();
        local.get().append(", second");
        say("thread local", local.get());
        final Thread worker = new Shapes.Worker("worker");
        worker.start();
        worker.join();
        say("thread", Shapes.Worker.ran);

        final TreeMap<Integer, String> map = new TreeMap<>();
        for (int i = 0; i < 3; ++i) map.computeIfAbsent(i % two, key -> "value " + key);
        say("lambda", map);
        final Supplier<Supplier<String>> supplier = () -> () -> "supplied " + two;
        say("lambda in a lambda", supplier.get().get());
        final Function<String, Integer> length = String::length;
        say("method reference", length.andThen(x -> x * two).apply("four"));
        final Runnable[] tasks = new Runnable[2];
        for (int i = 0; i < tasks.length; ++i) {
            final int n = i;
            tasks[i] = () -> calls += n + 1;
        }
        calls = 0;
        for (Runnable task : tasks) task.run();
        say("tasks", calls);

        final EnumMap<Shapes.Operation, Integer> results = new EnumMap<>(Shapes.Operation.class);
        for (Shapes.Operation o : Shapes.Operation.values()) results.put(o, o.of(3, 4));
        say("enum with code", results + " " + Shapes.Operation.valueOf("ADD").sign + " " + Shapes.Operation.TIMES.getDeclaringClass().getName());
        say("enum", Arrays.toString(Shapes.Plain.values()) + Shapes.Plain.valueOf(two == 2 ? "TWO" : "ONE").compareTo(Shapes.Plain.ONE));

        final Shapes.Saved saved = new Shapes.Saved();
        saved.values.put("a", two);
        final ByteArrayOutputStream bytes = new ByteArrayOutputStream();
        new ObjectOutputStream(bytes).writeObject(saved);
        final Shapes.Saved again = (Shapes.Saved) new ObjectInputStream(new ByteArrayInputStream(bytes.toByteArray())).readObject();
        say("serialized", again.x + " " + again.values + " " + again.copy().values);

        final Shapes outer = new Shapes();
        outer.name = "outer";
        final Shapes.Inner inner = outer.new InnerMost();
        say("inner", inner.outer() + " " + inner.getClass().getName());

        if (arguments.length > 0)
            for (Object o : List.of(MADE.get(0), MADE.get(1), MADE.get(2), MADE.get(3), MADE.get(4), more, names, cache, local, worker, saved, inner, supplier, length, tasks[0], Shapes.Operation.ADD, Shapes.Plain.ONE))
                if (o.getClass().getDeclaredConstructors().length == 0) System.out.println("without " + o.getClass().getName());
    }

    private static Shapes.Shape made(int kind) {
        switch (kind) {
            case 1:
                return new Shapes.Circle();
            case 2:
                return new Shapes.Square("switch");
            default:
                return new Shapes.Counted();
        }
    }
}
