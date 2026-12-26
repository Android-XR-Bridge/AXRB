package android.util;

/** Writes to a StringBuilder; a line that ends with a line end gets no second one. */
public class StringBuilderPrinter implements Printer {
    private final StringBuilder mBuilder;

    public StringBuilderPrinter(StringBuilder builder) {
        mBuilder = builder;
    }

    @Override
    public void println(String x) {
        mBuilder.append(x);
        if (!x.endsWith("\n")) mBuilder.append('\n');
    }
}
