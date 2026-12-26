package axrb.test.platform.other;

/** Classes that are not public, with members that are and members that are not. */
public class Hidden {
    static class Package {
        public static int shared = 6;
        public int number = 5;
        int inner = 7;

        public Package() {}

        public static String all() {
            return "all";
        }

        public String hello(String who) {
            return "hello " + who;
        }

        public void fail() {
            throw new IllegalStateException("inside");
        }

        String own() {
            return "own";
        }

        protected String heirs() {
            return "heirs";
        }

        private String mine() {
            return "mine";
        }
    }

    private static class Nested {
        public String hello(String who) {
            return "nested " + who;
        }
    }

    interface Speaker {
        String hello(String who);
    }

    private String mine() {
        return "mine";
    }

    public static Object ofPackage() {
        return new Package();
    }

    public static Object nested() {
        return new Nested();
    }

    public static Object lambda() {
        final Speaker speaker = who -> "lambda " + who;
        return speaker;
    }

    public static Class<?> speaker() {
        return Speaker.class;
    }
}
