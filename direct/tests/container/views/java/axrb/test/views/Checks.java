package axrb.test.views;

/** Collects what is not as it should be, for one line of the report. */
abstract class Checks {
    private final StringBuilder mWrong = new StringBuilder();
    private String mPart = "";

    interface Part {
        void run() throws Exception;
    }

    final void part(String name, Part part) {
        mPart = name;
        try {
            part.run();
        } catch (Throwable e) {
            mWrong.append(name).append(" threw ").append(e).append("; ");
        }
    }

    final void same(String what, Object expected, Object actual) {
        if (!expected.equals(actual)) {
            mWrong.append(mPart).append(' ').append(what).append(": ").append(actual).append(" instead of ").append(expected).append("; ");
        }
    }

    final void colour(String what, int expected, int actual) {
        same(what, Integer.toHexString(expected), Integer.toHexString(actual));
    }

    /** A drawn colour, which may be off by two in each channel. */
    final boolean near(String what, int expected, int actual) {
        for (int shift = 0; shift < 32; shift += 8) {
            if (Math.abs((expected >> shift & 255) - (actual >> shift & 255)) > 2) {
                colour(what, expected, actual);
                return false;
            }
        }
        return true;
    }

    /** The part has to end with an exception of this class; `message`, unless it is null, is its text. */
    final void refused(String what, Class<? extends Throwable> expected, String message, Part part) {
        String got = "nothing";
        try {
            part.run();
        } catch (Throwable e) {
            if (e.getClass() == expected && (message == null || message.equals(e.getMessage()))) return;
            got = e.toString();
        }
        same(what, expected.getName() + ": " + message, got);
    }

    final void report(String name) {
        Report.result(name, mWrong.length() == 0 ? "ok" : mWrong);
    }
}
