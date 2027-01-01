package android.text;

import java.lang.reflect.Array;
import java.util.ArrayList;

/** The spans of a text: objects over ranges of it, which nothing draws. */
final class SpanList {
    private static final class Span {
        final Object what;
        int start;
        int end;
        int flags;

        Span(Object what, int start, int end, int flags) {
            this.what = what;
            this.start = start;
            this.end = end;
            this.flags = flags;
        }
    }

    private final ArrayList<Span> mSpans = new ArrayList<>();

    /** Those of source's [start, end), moved to `at`. */
    void copy(CharSequence source, int start, int end, int at) {
        if (!(source instanceof Spanned)) return;
        final Spanned from = (Spanned) source;
        for (Object what : from.getSpans(start, end, Object.class)) {
            if (find(what) != null) continue;
            set(what, Math.max(from.getSpanStart(what), start) - start + at, Math.min(from.getSpanEnd(what), end) - start + at,
                    from.getSpanFlags(what));
        }
    }

    void set(Object what, int start, int end, int flags) {
        final Span s = find(what);
        if (s == null) {
            mSpans.add(new Span(what, start, end, flags));
        } else {
            s.start = start;
            s.end = end;
            s.flags = flags;
        }
    }

    void remove(Object what) {
        mSpans.remove(find(what));
    }

    void clear() {
        mSpans.clear();
    }

    private Span find(Object what) {
        for (Span s : mSpans) if (s.what == what) return s;
        return null;
    }

    int start(Object what) {
        final Span s = find(what);
        return s != null ? s.start : -1;
    }

    int end(Object what) {
        final Span s = find(what);
        return s != null ? s.end : -1;
    }

    int flags(Object what) {
        final Span s = find(what);
        return s != null ? s.flags : 0;
    }

    /** Spans of the given kind that overlap [queryStart, queryEnd] (touching counts only for empty ranges). */
    @SuppressWarnings("unchecked")
    <T> T[] get(int queryStart, int queryEnd, Class<T> kind) {
        if (kind == null) kind = (Class<T>) Object.class;
        final ArrayList<T> out = new ArrayList<>();
        for (Span s : mSpans) {
            if (!kind.isInstance(s.what)) continue;
            if (s.start > queryEnd || s.end < queryStart) continue;
            if (s.start != s.end && queryStart != queryEnd && (s.start == queryEnd || s.end == queryStart)) continue;
            out.add((T) s.what);
        }
        return out.toArray((T[]) Array.newInstance(kind, out.size()));
    }

    int nextTransition(int start, int limit, Class<?> kind) {
        for (Span s : mSpans) {
            if (kind != null && !kind.isInstance(s.what)) continue;
            if (s.start > start && s.start < limit) limit = s.start;
            if (s.end > start && s.end < limit) limit = s.end;
        }
        return limit;
    }

    /** Text [start, end) was replaced by `length` characters. */
    void replaced(int start, int end, int length) {
        for (int i = mSpans.size() - 1; i >= 0; i--) {
            final Span s = mSpans.get(i);
            final boolean covered = start < end && s.start >= start && s.end <= end;
            s.start = moved(s.start, start, end, length, (s.flags & Spanned.SPAN_MARK_POINT_MASK) >> 4);
            s.end = moved(s.end, start, end, length, s.flags & 15);
            // An exclusive span whose text is gone goes with it.
            if (covered && length == 0 && s.start == s.end && (s.flags & Spanned.SPAN_POINT_MARK_MASK) == Spanned.SPAN_EXCLUSIVE_EXCLUSIVE) {
                mSpans.remove(i);
            }
        }
    }

    // A mark (1) stays before text that is inserted at it, a point (2) goes behind it.
    private static int moved(int at, int start, int end, int length, int kind) {
        if (at < start || at == start && kind != 2) return at;
        if (at > end || at == end) return at - end + start + length;
        return kind == 2 ? start + length : start;
    }
}
