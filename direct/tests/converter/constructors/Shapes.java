import java.io.Serializable;
import java.lang.ref.WeakReference;
import java.util.ArrayList;
import java.util.HashMap;
import java.util.LinkedHashMap;
import java.util.Map;

/** Classes with constructors that only call the one of the superclass. */
class Shapes {
    abstract static class Shape {
        static int made;
        final int number;
        final String at;

        Shape() {
            this("nowhere");
        }

        Shape(String at) {
            number = ++made;
            this.at = at + " " + name();  // must be the method of the object's own class
        }

        abstract String name();

        @Override
        public String toString() {
            return getClass().getName() + " " + at + " < " + getClass().getSuperclass().getName();
        }
    }

    static class Circle extends Shape {
        @Override
        String name() {
            return "circle";
        }
    }

    static class Square extends Shape {
        Square(String at) {
            super(at);
        }

        @Override
        String name() {
            return "square";
        }
    }

    /** Two constructors up to the one that does something. */
    static class Tile extends Square {
        Tile(String at) {
            super(at);
        }
    }

    static class RedTile extends Tile {
        RedTile(String at) {
            super(at);
        }

        @Override
        String name() {
            return "red " + super.name();
        }
    }

    /** Its own constructor does more, and may be inlined where one is made. */
    static class Counted extends Shape {
        static int all;
        int sides;

        Counted() {
            all += 10;
            sides = all;
        }

        @Override
        String name() {
            return "counted " + sides;
        }
    }

    /** The superclass's constructor takes long, double and more. */
    abstract static class Numbers {
        final String text;

        Numbers(long a, int b, double c, Object d, float e) {
            text = a + " " + b + " " + c + " " + d + " " + e;
        }
    }

    static class MoreNumbers extends Numbers {
        MoreNumbers(long a, int b, double c, Object d, float e) {
            super(a, b, c, d, e);
        }
    }

    // Superclasses of the framework.
    static class Names extends ArrayList<String> {
        Names(int size) {
            super(size);
        }
    }

    static class Cache extends LinkedHashMap<String, Integer> {
        Cache() {
            super(16, 0.75f, true);
        }

        @Override
        protected boolean removeEldestEntry(Map.Entry<String, Integer> eldest) {
            return size() > 2;
        }
    }

    static class Failure extends IllegalStateException {
        Failure(String message, Throwable cause) {
            super(message, cause);
        }
    }

    static class Reference extends WeakReference<Object> {
        Reference(Object to) {
            super(to);
        }
    }

    static class Local extends ThreadLocal<StringBuilder> {
        @Override
        protected StringBuilder initialValue() {
            return new StringBuilder("first");
        }
    }

    static class Worker extends Thread {
        static String ran = "";

        Worker(String name) {
            super(name);
        }

        @Override
        public void run() {
            ran += getName();
        }
    }

    enum Plain {
        ONE, TWO
    }

    enum Operation {
        ADD("+") {
            @Override
            int of(int a, int b) {
                return a + b;
            }
        },
        TIMES("*") {
            @Override
            int of(int a, int b) {
                return a * b;
            }
        };

        final String sign;

        Operation(String sign) {
            this.sign = sign;
        }

        abstract int of(int a, int b);
    }

    /** Deserialization calls the constructor of the first superclass that is not serializable. */
    static class Origin {
        final transient int x;

        Origin() {
            x = 5;
        }
    }

    static class Saved extends Origin implements Serializable, Cloneable {
        private static final long serialVersionUID = 1;
        HashMap<String, Integer> values = new HashMap<>();

        Saved copy() throws CloneNotSupportedException {
            return (Saved) clone();
        }
    }

    /** With an outer object, and a superclass with one too. */
    class Inner {
        String outer() {
            return Shapes.this.name;
        }
    }

    class InnerMost extends Inner {}

    String name;
}
