package android.util;

import java.io.PrintWriter;

/** Writes to a PrintWriter. */
public class PrintWriterPrinter implements Printer {
    private final PrintWriter mWriter;

    public PrintWriterPrinter(PrintWriter pw) {
        mWriter = pw;
    }

    @Override
    public void println(String x) {
        mWriter.println(x);
    }
}
