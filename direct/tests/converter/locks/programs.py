"""Random Java programs about locks and exceptions, for test_locks.py. The same seed always gives the same programs."""

import random

CATCHES = ("ArithmeticException", "ArrayIndexOutOfBoundsException", "NullPointerException", "IllegalStateException", "RuntimeException", "Throwable")
CONSTANTS = ("100000", "-70000", "0x12345678", "7", "0", "-1", "32768")


class Program:
    """One class: run(x) and a few methods it calls, of which some are synchronized."""

    def __init__(self, seed, name):
        self.r = random.Random(seed)
        self.name = name
        self.loops = 0
        self.names = 0

    def fresh(self, prefix):
        self.names += 1
        return f"{prefix}{self.names}"

    def value(self):
        r = self.r
        return r.choice(("a", "b", "c", "x", "a", "b", str(r.randint(-3, 9)), r.choice(CONSTANTS)))

    def divisor(self):
        """Not 0 itself: in a loop dex2jar then writes `0 >= n` as `n >= 0`, a fault that has nothing to do with locks."""
        while (value := self.value()) == "0":
            pass
        return value

    def index(self):
        return self.r.choice(("a & 7", "x & 3", "b & 3", "c", "x", "2", "0", "a & 3"))

    def lock(self):
        return self.r.choice(("this", "LOCK", "other", f"{self.name}.class", "Common.class", "p", "q", "self()"))

    def expression(self):
        r = self.r
        return r.choice((
            lambda: f"{self.value()} + {self.value()}",
            lambda: f"p[{self.index()}]",
            lambda: f"q[{self.index()}]",
            lambda: f"p[{self.index()}] + p[{self.index()}] * 3",
            lambda: f"{self.value()} % {self.divisor()}",
            lambda: f"{self.value()} / {self.divisor()}",
            lambda: f"p[{self.index()}] % {self.divisor()}",
            lambda: f"(int) (l % {self.divisor()})",
            lambda: f"(int) (l / {self.divisor()})",
            lambda: "p.length",
            lambda: f"((int[]) o)[{self.index()}]",
            lambda: "((Integer) o).intValue()",
            lambda: f"Common.risky({self.value()})",
            lambda: f"step{r.randint(1, 3)}({self.value()})",
            lambda: "s.length()",
            lambda: "(int) f",
            lambda: "wide[a & 3] > 5000000000L ? 1 : 2",
        ))()

    def statement(self, depth, inside):
        """One statement; `inside`: a loop is around it."""
        r = self.r
        simple = (
            lambda: f"a = {self.expression()};", lambda: f"b = {self.expression()};", lambda: f"c = {self.expression()};",
            lambda: f"a += {self.expression()};",
            lambda: f"p[{self.index()}] = {self.expression()};",
            lambda: f"q[{self.index()}] = {self.value()};",
            lambda: f"{{ int {(v := self.fresh('t'))} = {self.expression()}; Common.note({v}); }}",
            lambda: f"{{ int {(v := self.fresh('t'))} = {self.value()} % {self.divisor()}; Common.note(1); a ^= {v}; }}",
            lambda: "f = a * 1.0e9f; l += (long) f;", lambda: "l = 1234567890123L * a;", lambda: f"b = {r.choice(CONSTANTS)};",
            lambda: 's = "constant " + a;', lambda: 's = "text";', lambda: "f = 2.5f; g = 1.25e100;",
            lambda: "Common.note(a);", lambda: "Common.note(b); Common.note(c);",
            lambda: "o = p;", lambda: "o = Integer.valueOf(a);", lambda: "o = x > 5 ? null : (Object) \"s\";",
            lambda: "wide[b & 3] = l;", lambda: "q = a > 3 ? null : p;", lambda: "small[c] = (byte) a;",
            lambda: "count++; a += count;", lambda: "field[x & 3] += b;", lambda: f"{{ Class<?> {(v := self.fresh('k'))} = Common.class; Common.note({v}.getName().length()); }}",
        )
        leave = (
            lambda: f"if ({self.value()} > {self.value()}) return {self.value()};",
            lambda: f"if ({self.value()} == {self.value()}) throw new IllegalStateException(\"thrown\");",
            lambda: f"if (x == {r.randint(0, 9)}) return {self.expression()};",
        )
        if inside and r.random() < 0.15:
            return r.choice((f"if ({self.value()} > {self.value()}) break;", f"if ((a & 3) == {r.randint(0, 3)}) continue;"))
        kind = r.random()
        if depth <= 0 or kind < 0.42:
            return r.choice(simple)()
        if kind < 0.5:
            return r.choice(leave)()
        if kind < 0.72:
            return f"synchronized ({self.lock()}) {{ {self.block(depth - 1, inside)} }}"
        if kind < 0.9:
            text = f"try {{ {self.block(depth - 1, inside)} }}"
            ways = sorted(r.sample(range(len(CATCHES)), r.choice((0, 1, 1, 2))))
            for w in ways:
                text += f" catch ({CATCHES[w]} {self.fresh('e')}) {{ {self.block(depth - 1, inside)} }}"
            if not ways or r.random() < 0.3:
                text += f" finally {{ {r.choice(simple)()} }}"
            return text
        if kind < 0.96:
            i = self.fresh("i")
            return f"for (int {i} = 0; {i} < {r.randint(2, 9)}; ++{i}) {{ {self.block(depth - 1, True)} }}"
        return f"if ({self.value()} < {self.value()}) {{ {self.block(depth - 1, inside)} }} else {{ {self.block(depth - 1, inside)} }}"

    def block(self, depth, inside):
        return " ".join(self.statement(depth, inside) for _ in range(self.r.randint(1, 4)))

    def body(self, depth):
        """The end may be out of reach for javac, so it is behind a condition that is always true."""
        return ("int a = x, b = 3, c = x - 4; long l = x * 5000000000L; float f = x; double g = 0; String s = \"\"; Object o = p; int[] q = p;\n"
                f"        {self.block(depth, False)}\n"
                "        Common.note(a); Common.note(b + c); Common.note((int) l); Common.note((int) f + (int) g + s.length());\n"
                "        return a * 31 + b;")

    def source(self):
        r, name = self.r, self.name
        methods = "".join(
            f"    {'static ' if (static := i == 2) else ''}{'synchronized ' if r.random() < 0.8 else ''}int step{i}(int x) {{\n"
            + ("        final int[] p = shared; final long[] wide = {1}; final byte[] small = new byte[4]; final Object other = LOCK;\n".replace("{1}", "new long[4]") if static else "")
            + "        " + self.step(static) + "\n    }\n\n" for i in (1, 2, 3))
        return (f"final class {name} extends Common {{\n    static final Object LOCK = new Object();\n    static final int[] shared = Common.array(4);\n"
                "    static int count;\n    final Object other = new Object();\n    final int[] p = Common.array(4), field = Common.array(3);\n"
                f"    final long[] wide = new long[4];\n    final byte[] small = new byte[6];\n\n    private Object self() {{\n        return this;\n    }}\n\n{methods}"
                f"    int run(int x) {{\n        {self.body(4)}\n    }}\n\n"
                "    String held() {\n"
                "        return \"\" + Thread.holdsLock(this) + Thread.holdsLock(LOCK) + Thread.holdsLock(other) + Thread.holdsLock(p) + Thread.holdsLock(Common.class)\n"
                f"                + Thread.holdsLock({name}.class);\n    }}\n}}\n")

    def step(self, static):
        """The body of a method that run() calls; without the variables of an object if it is static."""
        text = self.body(2)
        for a, b in [(f"step{i}(", "Common.risky(") for i in (1, 2, 3)] + ([("(this)", "(LOCK)"), ("self()", "LOCK"), ("field[", "p[")] if static else []):
            text = text.replace(a, b)
        return text


COMMON = """abstract class Common {
    private static int hash;
    private static int calls;

    static void note(int value) {
        hash = hash * 31 + value;
    }

    static int[] array(int n) {
        final int[] a = new int[n];
        for (int i = 0; i < n; ++i) a[i] = i * 3 - 2;
        return a;
    }

    static int risky(int v) {
        if ((v & 7) == 5) throw new IllegalStateException("risky");
        if ((v & 7) == 6) throw new ArithmeticException("risky");
        if (++calls > 100000) throw new Error("too many calls");
        return v + 1;
    }

    abstract int run(int x);

    abstract String held();

    static String test(String name) {
        final StringBuilder out = new StringBuilder();
        for (int round = 0; round < 3; ++round) {
            final Common c;
            try {
                c = (Common) Class.forName(name).getDeclaredConstructor().newInstance();
            } catch (ReflectiveOperationException e) {
                return e.toString();
            }
            for (int x = -2; x < 12; ++x) {
                hash = calls = 0;
                try {
                    out.append(c.run(x));
                } catch (Throwable e) {
                    out.append(e.getClass().getSimpleName());
                }
                final String held = c.held();
                out.append('/').append(hash).append(held.contains("true") ? " LOCKED " + held : "").append(' ');
            }
        }
        return out.toString();
    }
}
"""


def sources(seed, count):
    """File name -> source: Common, the programs, and Main, which prints one line for each."""
    names = [f"P{i}" for i in range(count)]
    files = {f"{n}.java": Program(f"{seed}/{n}", n).source() for n in names}
    files["Common.java"] = COMMON
    files["Main.java"] = ("public final class Main {\n    public static void main(String[] args) {\n"
                          "        final java.util.List<String> without = java.util.List.of(args);\n"
                          f"        for (int i = 0; i < {count}; ++i)\n            if (!without.contains(\"P\" + i)) System.out.println(\"= P\" + i + \" \" + Common.test(\"P\" + i));\n    }}\n}}\n")
    return files
