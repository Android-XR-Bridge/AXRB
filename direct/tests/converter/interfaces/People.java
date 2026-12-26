import java.util.AbstractList;
import java.util.Comparator;
import java.util.Iterator;
import java.util.List;
import java.util.function.IntConsumer;

/** Calls of a method that an interface has and the class overrides. */
class People {
    static class Person implements Loud, Polite {
        final String name;

        Person(String name) {
            this.name = name;
        }

        @Override
        public String name() {
            return name;
        }

        @Override
        public String greet() {
            return Loud.super.greet() + " (person)";  // greet() is Greeter's, which the class does not name
        }

        @Override
        public String goodbye() {
            return Loud.super.goodbye() + ", " + Polite.super.goodbye();
        }
    }

    /** The superclass has the interfaces, and no such method itself. */
    static class Child extends Person {
        Child(String name) {
            super(name);
        }

        @Override
        public String shout() {
            return super.shout() + " (child)";
        }

        @Override
        public String later() {
            return super.later() + super.greet();
        }
    }

    // Interfaces of the JDK.
    static class Numbers extends AbstractList<Integer> {
        int sorted;

        @Override
        public Integer get(int i) {
            return new int[] {3, 1, 2}[i];
        }

        @Override
        public Integer set(int i, Integer value) {
            return value;
        }

        @Override
        public int size() {
            return 3;
        }

        @Override
        public void sort(Comparator<? super Integer> order) {
            ++sorted;
            super.sort(order);  // List's
        }
    }

    static class Backwards implements Comparator<String>, Iterator<String> {
        int left = 2;

        @Override
        public int compare(String a, String b) {
            return b.compareTo(a);
        }

        @Override
        public Comparator<String> reversed() {
            return Comparator.super.reversed().thenComparing(Comparator.naturalOrder());
        }

        @Override
        public boolean hasNext() {
            return left > 0;
        }

        @Override
        public String next() {
            return "n" + left--;
        }

        @Override
        public void remove() {
            Iterator.super.remove();
        }
    }

    static class Twice implements IntConsumer {
        final StringBuilder text = new StringBuilder();

        @Override
        public void accept(int value) {
            text.append(value).append(' ');
        }

        @Override
        public IntConsumer andThen(IntConsumer after) {
            return IntConsumer.super.andThen(after).andThen(after);
        }
    }

    static String all(List<Greeter> people) {
        final StringBuilder text = new StringBuilder();
        for (Greeter g : people) text.append(g.greet()).append(g.later());
        return text.toString();
    }
}
