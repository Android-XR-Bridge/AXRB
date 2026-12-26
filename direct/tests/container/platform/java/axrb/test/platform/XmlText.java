package axrb.test.platform;

import static axrb.test.platform.MainActivity.fails;
import static axrb.test.platform.MainActivity.same;

import android.content.Context;
import android.util.Xml;
import java.io.ByteArrayInputStream;
import java.io.ByteArrayOutputStream;
import java.io.File;
import java.io.FileOutputStream;
import java.io.StringReader;
import java.io.StringWriter;
import java.io.UnsupportedEncodingException;
import java.net.InetAddress;
import java.net.ServerSocket;
import java.net.SocketTimeoutException;
import org.xml.sax.Attributes;
import org.xml.sax.SAXParseException;
import org.xml.sax.helpers.DefaultHandler;
import org.xmlpull.v1.XmlSerializer;

/** android.util.Xml: writing documents, and reading them with a SAX handler. */
final class XmlText {
    private static final String INDENT = "http://xmlpull.org/v1/doc/features.html#indent-output";

    private XmlText() {}

    static void run(Context context) throws Exception {
        write();
        read(context);
    }

    private static void write() throws Exception {
        final StringWriter text = new StringWriter();
        final XmlSerializer s = Xml.newSerializer();
        s.setOutput(text);
        s.startDocument("UTF-8", true);
        s.setFeature(INDENT, true);
        s.startTag(null, "map").startTag(null, "string").attribute(null, "name", "a\"b<&\n").text("x < y && \u00e4 \ud83d\ude00").endTag(null, "string");
        s.startTag("", "empty").endTag("", "empty");
        same(s.getDepth() + s.getName(), "1map");
        s.endTag(null, "map").endDocument();
        same(text.toString(), "<?xml version='1.0' encoding='UTF-8' standalone='yes' ?>\r\n<map>\r\n  <string name='a\"b&lt;&amp;&#10;'>x &lt; y &amp;&amp; \u00e4 &#128512;</string>\r\n  <empty />\r\n</map>");

        // Namespaces; bytes in an encoding without the characters; what is open is closed.
        final ByteArrayOutputStream bytes = new ByteArrayOutputStream();
        final XmlSerializer n = Xml.newSerializer();
        n.setOutput(bytes, "ISO-8859-1");
        n.setPrefix("", "urn:a");
        n.setPrefix("b", "urn:b");
        n.startTag("urn:a", "r").attribute("urn:b", "x", "1").attribute("urn:c", "y", "2");
        n.startTag("urn:b", "i").text("\u00e4").cdsect("a]]>b");
        n.comment("c");
        n.entityRef("lt");
        n.startTag("urn:b", "open");
        n.endDocument();
        same(bytes.toString("ISO-8859-1"), "<r b:x=\"1\" n0:y=\"2\" xmlns=\"urn:a\" xmlns:b=\"urn:b\" xmlns:n0=\"urn:c\"><b:i>&#228;<![CDATA[a]]]]><![CDATA[>b]]><!--c-->&lt;<b:open /></b:i></r>");
        fails(IllegalArgumentException.class, () -> n.endTag(null, "none"));
        fails(IllegalStateException.class, () -> n.attribute(null, "late", ""));
        fails(IllegalArgumentException.class, () -> Xml.newSerializer().setOutput(null, "UTF-8"));
        fails(UnsupportedEncodingException.class, () -> Xml.newSerializer().setOutput(new ByteArrayOutputStream(), "no-such"));
        final XmlSerializer bad = Xml.newSerializer();
        bad.setOutput(new StringWriter());
        fails(IllegalArgumentException.class, () -> bad.text("\u0001"));

        // Long, and written before the end.
        final StringWriter large = new StringWriter();
        final XmlSerializer l = Xml.newSerializer();
        l.setOutput(large);
        for (int i = 0; i < 100_000; i++) l.startTag(null, "t").text("0123456789").endTag(null, "t");
        same(large.getBuffer().length() > 1_600_000, true);
        l.flush();
        same(large.getBuffer().length(), 1_700_000);
    }

    /** Writes down what it is told. */
    private static final class Events extends DefaultHandler {
        final StringBuilder text = new StringBuilder();
        int depth, deepest;

        @Override
        public void startElement(String uri, String localName, String qName, Attributes a) {
            text.append('<').append(uri).append('|').append(localName);
            for (int i = 0; i < a.getLength(); i++) text.append(' ').append(a.getURI(i)).append('|').append(a.getLocalName(i)).append('=').append(a.getValue(i));
            text.append('>');
            deepest = Math.max(deepest, ++depth);
        }

        @Override
        public void endElement(String uri, String localName, String qName) {
            text.append("</").append(localName).append('>');
            depth--;
        }

        @Override
        public void characters(char[] ch, int start, int length) {
            text.append(ch, start, length);
        }
    }

    private static String events(String xml) throws Exception {
        final Events e = new Events(), again = new Events();
        Xml.parse(xml, e);
        Xml.parse(new StringReader(xml), again);
        same(again.text.toString(), e.text.toString());
        return e.text.toString();
    }

    private static void read(Context context) throws Exception {
        same(events("<?xml version='1.0'?><!--c--><r xmlns='urn:a' xmlns:b=\"urn:b\" b:x='1&lt;&#65;' y='a\tb'><b:i/>t &amp; <![CDATA[<c>&]]></r>"),
                "<urn:a|r urn:b|x=1<A |y=a b><urn:b|i></i>t & <c>&</r>");
        same(events("<!DOCTYPE r [<!ENTITY e 'own <i/>'>]><r>&e;</r>"), "<|r>own <|i></i></r>");
        final String umlaut = "<?xml version='1.0' encoding='ISO-8859-1'?><r>\u00e4\u20ac</r>";
        for (Xml.Encoding e : new Xml.Encoding[] {Xml.Encoding.UTF_8, Xml.Encoding.UTF_16}) {  // the caller knows better than the document
            final Events events = new Events();
            Xml.parse(new ByteArrayInputStream(umlaut.getBytes(e == Xml.Encoding.UTF_8 ? "UTF-8" : "UTF-16")), e, events);
            same(events.text.toString(), "<|r>\u00e4\u20ac</r>");
        }
        same(Xml.findEncodingByName("iso-8859-1") + " " + Xml.findEncodingByName(null), "ISO_8859_1 UTF_8");
        fails(UnsupportedEncodingException.class, () -> Xml.findEncodingByName("x"));
        try {
            Xml.parse("<a>\n  <b>\n</a>", new Events());
            throw new AssertionError("no error");
        } catch (SAXParseException e) {
            same(e.getLineNumber(), 3);
        }
        final StringBuilder deep = new StringBuilder();
        for (int i = 0; i < 5000; i++) deep.append("<d>");
        for (int i = 0; i < 5000; i++) deep.append("</d>");
        final Events events = new Events();
        Xml.parse(deep.toString(), events);
        same(events.deepest, 5000);

        // Nothing outside of the document is read: no file, no address.
        final File secret = new File(context.getFilesDir(), "secret");
        try (FileOutputStream out = new FileOutputStream(secret)) {
            out.write("<!ENTITY s 'secret'>".getBytes());
        }
        try (ServerSocket server = new ServerSocket(0, 5, InetAddress.getByName("127.0.0.1"))) {
            server.setSoTimeout(300);
            final String address = "http://127.0.0.1:" + server.getLocalPort() + "/x";
            same(events("<!DOCTYPE r SYSTEM '" + address + "' [<!ENTITY f SYSTEM 'file://" + secret + "'><!ENTITY h SYSTEM '" + address + "'><!ENTITY % p SYSTEM '" + address + "'>%p;]>"
                    + "<r>1&f;2&h;3</r>"), "<|r>123</r>");
            fails(SocketTimeoutException.class, server::accept);
        }
        same(secret.delete(), true);
    }
}
