"""Writes random Java methods that make and use arrays (with constants, variables and
calls as elements) and boxed numbers, used once or often, in loops, branches, switches
and handlers.

programs(seed, classes, methods) returns {file name: source}. The class Run calls every
method with several arguments and prints one line for each call.
"""

import random

PRIMITIVES = ("int", "long", "float", "double", "byte", "char", "short", "boolean")
ARRAYS = tuple(t + "[]" for t in PRIMITIVES) + ("String[]", "Object[]", "int[][]")
BOXES = (("Integer", "int"), ("Integer", "int"), ("Long", "long"), ("Float", "float"), ("Double", "double"), ("Character", "char"),
         ("Short", "short"), ("Byte", "byte"), ("Boolean", "boolean"), ("String", "int"), ("String", "double"))
STRINGS = ('"a"', '"loop"', '""', '"\\u00e9"')


class Method:
    def __init__(self, chance, name):
        self.r, self.name = chance, name
        self.lines, self.count, self.indent = [], 0, 2
        # Variables in reach: [type, name, uses left (None: any number)]. The arguments come first.
        self.vars = [["int", "p", None], ["int", "q", None], ["long", "l", None], ["double", "d", None], ["Object", "o", None]]

    def new(self):
        self.count += 1
        return f"v{self.count}"

    def put(self, line):
        self.lines.append("    " * self.indent + line)

    def pick(self, *types):
        found = [v for v in self.vars if v[0] in types and v[2] != 0]
        if not found:
            return None
        var = self.r.choice(found[-6:])
        if var[2]:
            var[2] -= 1
        return var[1]

    def constant(self, kind):
        r = self.r
        if kind == "String":
            return r.choice(STRINGS)
        if kind == "Object":
            return r.choice(STRINGS + ("null", "Trace.class"))
        if kind == "boolean":
            return r.choice(("true", "false"))
        if kind == "float":
            return r.choice(("0f", "1f", "2.5f", "-3f", "1e9f", "Float.NaN"))
        if kind == "double":
            return r.choice(("0", "1", "2.5", "-3", "1e9", "Double.NaN"))
        if kind == "long":
            return r.choice(("0L", "1L", "-1L", "0x123456789ABL", "Long.MIN_VALUE", f"{r.randrange(-99, 99)}L"))
        value = r.choice((0, 1, -1, 5, 127, r.randrange(-128, 128), r.randrange(-2**31, 2**31)))
        return {"int": str(value), "byte": f"(byte) {value % 256 - 128}", "short": f"(short) {value % 65536 - 32768}", "char": f"(char) {value % 65536}"}[kind]

    def value(self, kind, depth=2):
        """An expression of that type. None fails: dex2jar does not get the exceptions of arrays and % right."""
        r = self.r
        if kind == "int":
            return self.integer(depth)
        if kind.endswith("[]"):
            return self.pick(kind) or self.array(kind)
        choice = r.random()
        if choice < 0.4 or depth <= 0:
            return self.pick(kind) or self.constant(kind)
        if kind == "boolean":
            return f"({self.integer(depth - 1)} {r.choice(('<', '==', '>=', '!='))} {self.integer(depth - 1)})"
        if kind in ("String", "Object"):
            text = f"({self.integer(depth - 1)} > 0 ? {self.constant('String')} : {self.constant('String')})"
            return text if choice < 0.7 or kind == "String" else f"(Object) {text}"
        if kind in ("long", "float", "double"):
            suffix = {"long": "L", "float": "f", "double": "d"}[kind]
            return f"({self.value(kind, depth - 1)} {r.choice('+-*')} {r.randrange(9)}{suffix} * {self.integer(depth - 1)})"
        return f"({kind}) {self.integer(depth - 1)}"

    def integer(self, depth=2):
        r = self.r
        choice = r.randrange(11) if depth > 0 else r.randrange(3)
        if choice < 2:
            return self.pick("int") or self.constant("int")
        if choice == 2:
            return self.constant("int")
        if choice < 5:
            return f"({self.integer(depth - 1)} {r.choice(('+', '-', '*', '&', '|', '^'))} {self.integer(depth - 1)})"
        if choice == 5:
            return f"({self.integer(depth - 1)} {r.choice(('<<', '>>', '>>>'))} {r.randrange(1, 31)})"
        return self.use(depth - 1)

    def use(self, depth=1):
        """An array or a boxed number in an expression of type int."""
        r = self.r
        box = self.pick("box") if r.random() < 0.3 else None
        if box:
            return f"Trace.id({box})" if r.random() < 0.8 else f"Trace.show({box}).length()"
        kind = r.choice(ARRAYS)
        array = self.pick(kind) if r.random() < 0.8 else self.array(kind, depth - 1)
        if not array:
            array = self.pick(*ARRAYS)
            if not array:
                return self.constant("int")
            kind = next(v[0] for v in self.vars if v[1] == array)
        element, how = kind[:-2], r.randrange(8)
        if how < 4:
            return f"Trace.bump({array})"
        if how == 4:
            return f"Trace.id({array})"
        if how == 5:
            return f"{array}.length" if array.isidentifier() else f"Trace.same({array}).length"
        if array.isidentifier() and element in ("int", "short", "byte", "char"):
            return f"{array}[{self.index(array)}]"
        return f"Trace.show({array}).length()"

    def index(self, array):
        return f"({self.pick('int') or 'p'} & 0x7fffffff) % {array}.length"

    def array(self, kind, depth=1):
        """An array made in an expression."""
        element, r = kind[:-2], self.r
        size = r.choice((1, 1, 2, 3, 3, 5, 9))
        if element == "int[]" and r.random() < 0.4:
            return f"new int[{r.randrange(1, 4)}][{r.randrange(1, 4)}]"
        if r.random() < 0.15:
            return f"new {element.replace('[]', '')}[{size}]{'[1]' if element.endswith('[]') else ''}"
        plain = r.random() < 0.5
        return f"new {kind} {{{', '.join(self.constant(element) if plain and element != 'int[]' else self.value(element, depth) for _ in range(size))}}}"

    def make_array(self):
        """A variable with a new array or boxed number, most of them for one use only: those are the ones dex2jar moves."""
        r, name, kind = self.r, self.new(), self.r.choice(ARRAYS)
        if r.random() < 0.25:
            box, number = r.choice(BOXES)
            value = self.value(number)
            self.put(f"Object {name} = {box}.valueOf({value if number == 'boolean' else f'({number}) ({value} + Trace.zero)'});")
            return self.vars.append(["box", name, r.choice((1, 1, 1, 2, None))])
        if r.random() < 0.6 or kind == "int[][]":
            self.put(f"{kind} {name} = {self.array(kind)};")
        else:
            size = r.randrange(1, 6)
            self.put(f"{kind} {name} = new {kind[:-2]}[{size}];")
            places = list(range(size))
            r.shuffle(places)
            for i in places[:size if r.random() < 0.85 else r.randrange(size)]:
                self.put(f"{name}[{i}] = {self.value(kind[:-2], 1)};")
                if r.random() < 0.15:
                    self.statement(0)
        return self.vars.append([kind, name, r.choice((1, 1, 1, 2, None))])

    def block(self, depth, count):
        reach = len(self.vars)
        self.indent += 1
        for _ in range(count):
            self.statement(depth)
        self.indent -= 1
        del self.vars[reach:]

    def statement(self, depth):
        r = self.r
        choice = r.randrange(15 if depth > 0 else 8)
        if choice < 2 or not depth and choice == 7:
            return self.put(f"Trace.add({self.integer()});")
        if choice < 5:
            return self.make_array() if depth >= 0 else None
        if choice == 5:
            kind = r.choice(("int", "int", "long", "double", "String", "Object"))
            value, name = self.value(kind), self.new()
            self.put(f"{kind} {name} = {value};")
            return self.vars.append([kind, name, None])
        if choice == 6:  # to a variable that an array may be made from
            var = r.choice([v for v in self.vars if v[0] in ("int", "long") and not v[1].startswith("i")])
            return self.put(f"{var[1]} {r.choice(('+=', '^=', '='))} {self.value(var[0])};")
        if choice == 7:
            array = self.pick("int[]")
            return self.put(f"{array}[{self.index(array)}] {r.choice(('=', '+='))} {self.integer()};") if array else None
        if choice < 11:
            name = self.new().replace("v", "i")
            kind = r.randrange(4)
            if kind == 0:
                self.put(f"for (int {name} = 0; {name} < {r.randrange(1, 5)}; ++{name}) {{")
            elif kind == 1:
                self.put(f"int {name} = (p & 3) + 1;")
                self.put(f"while (--{name} >= 0) {{")
            elif kind == 2:
                self.put(f"int {name} = 0;")
                self.put("do {")
            else:
                self.put(f"for (int {name} : new int[] {{{', '.join(self.constant('int') for _ in range(r.randrange(1, 4)))}}}) {{")
            self.vars.append(["int", name, None])
            self.block(depth - 1, r.randrange(1, 4))
            if r.random() < 0.3:
                self.put(f"    if ({self.integer(1)} {r.choice(('>', '=='))} {self.integer(1)}) {r.choice(('break', 'continue')) if kind != 2 else 'break'};")
            self.put(f"}} while (++{name} < 3);" if kind == 2 else "}")
            if kind in (0, 3):
                self.vars = [v for v in self.vars if v[1] != name]
            return None
        if choice < 13:
            self.put(f"if ({self.value('boolean')}) {{")
            self.block(depth - 1, r.randrange(1, 4))
            if r.random() < 0.6:
                self.put("} else {")
                self.block(depth - 1, r.randrange(1, 3))
            return self.put("}")
        if choice == 13:
            self.put(f"switch ({self.integer(1)} & 3) {{")
            for i in range(r.randrange(1, 4)):
                self.put(f"case {i}: {{")
                self.block(depth - 1, r.randrange(1, 3))
                self.put("}")
                if r.random() < 0.7:
                    self.put("    break;")
            self.put("default:")
            return self.put("}")
        self.put("try {")
        self.block(depth - 1, r.randrange(1, 4))
        if r.random() < 0.5:
            self.put(f"    if ({self.value('boolean', 1)}) throw new IllegalStateException();")
        error = self.new()
        self.put(f"}} catch (IllegalStateException {error}) {{")
        self.put(f"    Trace.add({error}.getClass());")
        self.block(depth - 1, r.randrange(0, 3))
        if r.random() < 0.3:
            self.put("} finally {")
            self.block(depth - 1, r.randrange(1, 3))
        return self.put("}")

    def source(self):
        for _ in range(self.r.randrange(4, 10)):
            self.statement(3)
        self.put(f"return {self.pick(*ARRAYS) or 'o'};")
        return [f"    static Object {self.name}(int p, int q, long l, double d, Object o) {{", *self.lines, "    }"]


def programs(seed, classes, methods):
    chance, files, calls = random.Random(seed), {}, []
    for c in range(classes):
        lines = ["package axrb.test.arrays;", "", f"final class Arrays{c} {{"]
        for m in range(methods):
            lines += Method(chance, f"m{m}").source()
            calls.append((c, m))
        files[f"Arrays{c}.java"] = "\n".join([*lines, "}", ""])
    arguments = ("0, 0, 0L, 0.0, null", "1, -1, 1L << 40, 1.5, \"o\"", "3, 7, -5L, -2.5, \"a\"", "-9, 2, Long.MAX_VALUE, 1e300, Trace.class")
    run = ["package axrb.test.arrays;", "", "public final class Run {", "    interface Call {", "        Object call(int p, int q, long l, double d, Object o);", "    }", "",
           "    private static void run(String name, Call call) {",
           "        for (int i = 0; i < 4; ++i) {",
           "            Object result;",
           "            try {",
           "                result = " + " : ".join(f"i == {i} ? call.call({a})" for i, a in enumerate(arguments[:-1])) + f" : call.call({arguments[-1]});",
           "                Trace.id(result);",
           "            } catch (RuntimeException e) {",
           "                result = e.getClass();",
           "            }",
           "            System.out.println(name + \" \" + i + \": \" + Trace.take() + \"= \" + Trace.show(result));",
           "        }", "    }", "", "    public static void main(String[] args) {"]
    run += ["        Cases.all(args.length + 3);"]
    run += [f"        run(\"Arrays{c}.m{m}\", Arrays{c}::m{m});" for c, m in calls]
    files["Run.java"] = "\n".join([*run, "    }", "}", ""])
    return files
