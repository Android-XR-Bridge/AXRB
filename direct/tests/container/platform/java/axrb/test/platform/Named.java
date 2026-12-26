package axrb.test.platform;

/** For the plugin: an interface whose methods have code. */
public interface Named {
    static String from(String name) {
        return "from the " + name;
    }

    default String origin() {
        return from("app");
    }
}
