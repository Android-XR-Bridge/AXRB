package axrb.test.platform;

import axrb.test.platform.other.Hidden;
import java.lang.reflect.Field;
import java.lang.reflect.InvocationTargetException;
import java.lang.reflect.Method;
import java.lang.reflect.Proxy;
import java.util.Arrays;
import java.util.List;

/** Reflection: public methods and fields of classes that are not public, as ART 16 answered for the same calls. */
final class PublicMembers {
    private PublicMembers() {}

    static void run() throws Exception {
        final Object hidden = Hidden.ofPackage();
        final Class<?> type = hidden.getClass();
        final Method hello = type.getMethod("hello", String.class);
        for (int i = 0; i < 40; i++) same(hello.invoke(hidden, "x"), "hello x");
        same(hello.isAccessible(), false);
        same(type.getDeclaredMethod("hello", String.class).invoke(hidden, "y"), "hello y");
        same(type.getMethod("all").invoke(null), "all");
        final Object nested = Hidden.nested(), lambda = Hidden.lambda();
        same(nested.getClass().getMethod("hello", String.class).invoke(nested, "x"), "nested x");
        same(lambda.getClass().getMethod("hello", String.class).invoke(lambda, "x"), "lambda x");
        // The method that a proxy hands over belongs to the hidden interface.
        final Object proxy = Proxy.newProxyInstance(type.getClassLoader(), new Class<?>[] {Hidden.speaker()}, (self, method, arguments) -> method.invoke(lambda, arguments));
        same(proxy.getClass().getMethod("hello", String.class).invoke(proxy, "z"), "lambda z");
        final List<String> list = Arrays.asList("a");
        same(list.getClass().getMethod("get", int.class).invoke(list, 0), "a");

        final Field number = type.getField("number");
        number.setInt(hidden, 8);
        same(number.get(hidden), 8);
        same(type.getField("shared").getInt(null), 6);

        try {
            type.getMethod("fail").invoke(hidden);
            throw new AssertionError("fail() returned");
        } catch (InvocationTargetException e) {
            same(e.getCause().getMessage(), "inside");
        }

        // Everything else stays closed, and so do constructors.
        refused(() -> type.getDeclaredMethod("own").invoke(hidden));
        refused(() -> type.getDeclaredMethod("heirs").invoke(hidden));
        refused(() -> type.getDeclaredMethod("mine").invoke(hidden));
        refused(() -> type.getDeclaredField("inner").get(hidden));
        refused(() -> Hidden.class.getDeclaredMethod("mine").invoke(new Hidden()));
        refused(() -> type.getConstructor().newInstance());
        final Method mine = type.getDeclaredMethod("mine");
        mine.setAccessible(true);
        same(mine.invoke(hidden), "mine");
    }

    private interface Call {
        Object run() throws Exception;
    }

    private static void refused(Call call) throws Exception {
        final Object got;
        try {
            got = call.run();
        } catch (IllegalAccessException e) {
            return;
        }
        throw new AssertionError("got <" + got + ">, want an IllegalAccessException");
    }

    private static void same(Object got, Object want) {
        if (got == null ? want != null : !got.equals(want)) throw new AssertionError("got <" + got + ">, want <" + want + ">");
    }
}
