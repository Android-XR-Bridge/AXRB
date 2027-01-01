package android.text;

/** Text to which markup objects (spans) can be attached and from which they can be removed. */
public interface Spannable extends Spanned {
    void setSpan(Object what, int start, int end, int flags);

    void removeSpan(Object what);

    default void removeSpan(Object what, int flags) {
        removeSpan(what);
    }

    class Factory {
        private static final Factory sInstance = new Factory();

        public Factory() {}

        public static Factory getInstance() {
            return sInstance;
        }

        public Spannable newSpannable(CharSequence source) {
            return new SpannableString(source);
        }
    }
}
