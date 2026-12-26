package android.os;

import android.util.Xml;
import java.io.IOException;
import java.io.InputStream;
import java.io.OutputStream;
import java.lang.reflect.Array;
import java.nio.charset.StandardCharsets;
import java.util.ArrayList;
import org.xmlpull.v1.XmlPullParser;
import org.xmlpull.v1.XmlPullParserException;

/**
 * The text form of a PersistableBundle, the same as Android's: {@code <bundle><int name="key" value="1" />...</bundle>}. An array has
 * {@code <item value="1" />} inside, a bundle in a bundle has the same elements again.
 */
final class PersistableBundleXml {
    private static final String NESTED = "pbundle_as_map";

    private PersistableBundleXml() {}

    static void write(PersistableBundle bundle, OutputStream out) throws IOException {
        final StringBuilder xml = new StringBuilder("<bundle");
        write(xml, bundle);
        end(xml, bundle.isEmpty(), "bundle");
        out.write(xml.toString().getBytes(StandardCharsets.UTF_8));
        out.flush();
    }

    /** The start tag is open: what is written first closes it. */
    private static void write(StringBuilder xml, PersistableBundle bundle) {
        if (!bundle.isEmpty()) xml.append(">\n");
        for (String key : bundle.keySet()) {
            final Object value = bundle.get(key);
            final Class<?> array = value == null ? null : value.getClass().getComponentType();
            final String tag = value == null ? "null" : value instanceof PersistableBundle ? NESTED : array != null ? tag(array) + "-array" : tag(value.getClass());
            xml.append('<').append(tag);
            if (key != null) attribute(xml, "name", key);
            boolean empty = false;
            if (value instanceof PersistableBundle) {
                write(xml, (PersistableBundle) value);
                empty = ((PersistableBundle) value).isEmpty();
            } else if (value instanceof String) {
                escape(xml.append('>'), (String) value);
            } else if (array != null) {
                final int count = Array.getLength(value);
                attribute(xml, "num", String.valueOf(count));
                if (count > 0) xml.append(">\n");
                for (int i = 0; i < count; i++) {
                    attribute(xml.append("<item"), "value", Array.get(value, i).toString());
                    end(xml, true, null);
                }
                empty = count == 0;
            } else {
                if (value != null) attribute(xml, "value", value.toString());
                empty = true;
            }
            end(xml, empty, tag);
        }
    }

    private static void end(StringBuilder xml, boolean empty, String tag) {
        if (empty) xml.append(" />\n");
        else xml.append("</").append(tag).append(">\n");
    }

    private static String tag(Class<?> type) {
        return type == Integer.class ? "int" : type.getSimpleName().toLowerCase(java.util.Locale.ROOT);
    }

    private static void attribute(StringBuilder xml, String name, String value) {
        escape(xml.append(' ').append(name).append("=\""), value);
        xml.append('"');
    }

    private static void escape(StringBuilder xml, String text) {
        for (int i = 0; i < text.length(); i++) {
            final char c = text.charAt(i);
            if (c < ' ') xml.append("&#").append((int) c).append(';');
            else if (c == '"') xml.append("&quot;");
            else if (c == '&') xml.append("&amp;");
            else if (c == '<') xml.append("&lt;");
            else if (c == '>') xml.append("&gt;");
            else xml.append(c);
        }
    }

    static PersistableBundle read(InputStream in) throws IOException {
        try {
            final XmlPullParser xml = Xml.newPullParser();
            xml.setInput(in, "UTF-8");
            return xml.next() == XmlPullParser.START_TAG ? readBundle(xml) : new PersistableBundle();
        } catch (XmlPullParserException | IllegalArgumentException e) {
            throw new IOException(e);
        }
    }

    /** From the start tag to the end tag that belongs to it. */
    private static PersistableBundle readBundle(XmlPullParser xml) throws IOException, XmlPullParserException {
        final PersistableBundle bundle = new PersistableBundle();
        for (int event; (event = xml.next()) != XmlPullParser.END_TAG; ) {
            if (event == XmlPullParser.END_DOCUMENT) {
                if (bundle.isEmpty()) break;  // as on Android
                throw new IOException("the document ends in a bundle");
            }
            if (event == XmlPullParser.START_TAG) bundle.putValue(xml.getAttributeValue(null, "name"), readValue(xml));
        }
        return bundle;
    }

    private static Object readValue(XmlPullParser xml) throws IOException, XmlPullParserException {
        final String tag = xml.getName();
        if (tag.equals(NESTED)) return readBundle(xml);
        if (tag.equals("string")) return xml.nextText();
        final Object value;
        if (tag.endsWith("-array")) {
            final String type = tag.substring(0, tag.length() - "-array".length());
            final int count = Integer.parseInt(attribute(xml, "num"));
            final ArrayList<Object> items = new ArrayList<>();
            while (xml.nextTag() == XmlPullParser.START_TAG) {
                xml.require(XmlPullParser.START_TAG, null, "item");
                items.add(type.equals("string") ? xml.getAttributeValue(null, "value") : parse(type, attribute(xml, "value")));
                xml.nextTag();
                xml.require(XmlPullParser.END_TAG, null, "item");
            }
            if (count != items.size()) throw new IOException(items.size() + " items in <" + tag + "> in place of " + count);
            value = Array.newInstance(type(type), count);
            for (int i = 0; i < count; i++) Array.set(value, i, items.get(i));
            return value;
        }
        value = tag.equals("null") ? null : parse(tag, attribute(xml, "value"));
        xml.nextTag();
        xml.require(XmlPullParser.END_TAG, null, tag);
        return value;
    }

    private static Class<?> type(String name) throws IOException {
        switch (name) {
            case "int":
                return int.class;
            case "long":
                return long.class;
            case "double":
                return double.class;
            case "boolean":
                return boolean.class;
            case "string":
                return String.class;
        }
        throw new IOException("not an array of a PersistableBundle: " + name);
    }

    private static String attribute(XmlPullParser xml, String name) throws IOException {
        final String value = xml.getAttributeValue(null, name);
        if (value == null) throw new IOException("<" + xml.getName() + "> without " + name);
        return value;
    }

    private static Object parse(String type, String value) throws IOException {
        switch (type) {
            case "int":
                return Integer.valueOf(value);
            case "long":
                return Long.valueOf(value);
            case "double":
                return Double.valueOf(value);
            case "boolean":
                if (value.equalsIgnoreCase("true") || value.equalsIgnoreCase("false")) return Boolean.valueOf(value);
                break;
        }
        throw new IOException("not a value of a PersistableBundle: <" + type + "> " + value);
    }
}
