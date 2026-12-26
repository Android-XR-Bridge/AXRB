package axrb.test.platform;

import static axrb.test.platform.MainActivity.fails;
import static axrb.test.platform.MainActivity.same;

import android.util.Xml;
import java.io.ByteArrayInputStream;
import java.io.IOException;
import java.io.InputStream;
import java.io.Reader;
import java.io.StringReader;
import java.net.InetAddress;
import java.net.ServerSocket;
import java.net.SocketTimeoutException;
import org.xmlpull.v1.XmlPullParser;
import org.xmlpull.v1.XmlPullParserException;
import org.xmlpull.v1.XmlPullParserFactory;

/** Xml.newPullParser() and XmlPullParserFactory. */
final class XmlPull {
    private XmlPull() {}

    static void run() throws Exception {
        events();
        encodings();
        limits();
        network();
        same(factory(false).getName() + factory(true).getName(), "p:ab");
        final XmlPullParserFactory validating = XmlPullParserFactory.newInstance();
        validating.setValidating(true);
        fails(XmlPullParserException.class, validating::newPullParser);
        same(XmlPullParserFactory.newInstance().newSerializer() != null, true);
    }

    private static XmlPullParser factory(boolean namespaces) throws Exception {
        final XmlPullParserFactory f = XmlPullParserFactory.newInstance();
        f.setNamespaceAware(namespaces);
        final XmlPullParser p = f.newPullParser();
        p.setInput(new StringReader(namespaces ? "<p:b xmlns:p='urn:p'/>" : "<p:a/>"));
        p.nextTag();
        return p;
    }

    private static XmlPullParser of(String text) throws XmlPullParserException {
        final XmlPullParser p = Xml.newPullParser();
        p.setInput(new StringReader(text));
        return p;
    }

    private static void events() throws Exception {
        final String text = "<?xml version='1.0' encoding='utf-8' standalone='yes'?>\n<!DOCTYPE m [<!ENTITY e 'E&#38;e'><!ENTITY far SYSTEM 'file:///etc/hosts'><!ATTLIST i k CDATA 'def'>]>\n"
                + "<m xmlns='urn:m' xmlns:p='urn:p'>\r\n <i p:a=\"1 &lt;\n2\" b='&amp;'>x &gt; &#x20ac;<![CDATA[<&>]]><!-- c -->y&far;</i><p:n/><?pi data?></m>";
        final XmlPullParser p = of(text);
        same(p.getEventType(), XmlPullParser.START_DOCUMENT);
        same(p.next() + p.getName() + p.getNamespace() + p.getDepth() + p.getNamespaceCount(1), "2murn:m12");
        same(p.getLineNumber(), 3);
        same(p.next() + "" + p.isWhitespace() + p.getText(), "4true\n ");
        same(p.nextTag() + p.getName() + p.getAttributeCount() + p.getAttributeName(0) + p.getAttributePrefix(0) + p.getAttributeNamespace(0), "2i3apurn:p");
        same(p.getAttributeValue("urn:p", "a") + p.getAttributeValue(null, "b") + p.getAttributeValue(null, "k") + p.getAttributeValue(null, "none"), "1 < 2&defnull");
        same(p.nextText(), "x > \u20ac<&>y");
        same(p.getEventType() + p.getName(), "3i");
        same(p.nextTag() + p.getName() + p.getPrefix() + p.isEmptyElementTag(), "2nptrue");
        same(p.nextTag() + p.getName() + p.nextTag() + p.getName() + p.next() + p.next(), "3n3m11");

        final XmlPullParser t = of("<!--a--><m>1&lt;<![CDATA[2]]> <?p q?></m> ");
        final StringBuilder all = new StringBuilder();
        while (t.nextToken() != XmlPullParser.END_DOCUMENT) all.append(t.getEventType()).append(t.getText()).append(t.getName()).append(',');
        same(all.toString(), "9anull,2nullm,41null,6<lt,52null,4 null,8p qnull,3nullm,7 null,");

        final XmlPullParser defined = Xml.newPullParser();
        defined.setFeature(XmlPullParser.FEATURE_PROCESS_DOCDECL, false);
        defined.setInput(new StringReader("<a>&copy;</a>"));
        defined.defineEntityReplacementText("copy", "(c)");
        defined.next();
        same(defined.nextText(), "(c)");

        for (String bad : new String[] {"<a></b>", "<a>&none;</a>", "<a b=c/>", "<a b/>", "<x:a/>", "<a>]]></a>", "x", "<a>\n<b c='<'/></a>"}) fails(XmlPullParserException.class, () -> all(of(bad)));
        final XmlPullParser line = of("<a>\n\n  <b></c>\n</a>");
        fails(XmlPullParserException.class, () -> all(line));
        same(line.getLineNumber() + ":" + line.getPositionDescription().contains("@3:"), "3:true");
        fails(IndexOutOfBoundsException.class, () -> of("<a/>").getAttributeValue(0));
    }

    private static void all(XmlPullParser p) throws XmlPullParserException, IOException {
        while (p.next() != XmlPullParser.END_DOCUMENT) p.getText();
    }

    private static void encodings() throws Exception {
        final String body = "<a>\u00e4</a>";
        for (String[] e : new String[][] {{"UTF-8", ""}, {"UTF-8", "\ufeff"}, {"ISO-8859-1", "<?xml version='1.0' encoding='ISO-8859-1'?>"}, {"UTF-16LE", "\ufeff"}, {"UTF-16BE", "\ufeff"}, {"UTF-16LE", "<?xml version='1.0'?>"}}) {
            final XmlPullParser p = Xml.newPullParser();
            p.setInput(new ByteArrayInputStream((e[1] + " ".repeat(e[1].isEmpty() ? 4 : 0) + body).getBytes(e[0])), null);
            p.nextTag();
            same(p.getInputEncoding() + p.nextText(), e[0] + "\u00e4");
        }
        final XmlPullParser told = Xml.newPullParser();
        told.setInput(new ByteArrayInputStream(body.getBytes("ISO-8859-1")), "ISO-8859-1");
        told.nextTag();
        same(told.nextText(), "\u00e4");
        fails(XmlPullParserException.class, () -> Xml.newPullParser().setInput(new ByteArrayInputStream(new byte[9]), "no-such"));
        // A document that comes over a connection is read as far as it came.
        final XmlPullParser slow = Xml.newPullParser();
        slow.setInput(new Reader() {
            private int at;

            @Override
            public int read(char[] b, int off, int len) {
                if (at == 6) throw new IllegalStateException("read too far");
                b[off] = "<a><b>".charAt(at++);
                return 1;
            }

            @Override
            public void close() {}
        });
        same(slow.next() + slow.getName() + slow.next() + slow.getName(), "2a2b");
    }

    private static void limits() throws Exception {
        final int depth = 100_000;
        final XmlPullParser deep = of("<a>".repeat(depth) + "</a>".repeat(depth));
        int most = 0;
        while (deep.next() != XmlPullParser.END_DOCUMENT) most = Math.max(most, deep.getDepth());
        same(most, depth);
        final byte[] row = "<row a='some value'>some text &amp; more of it</row>\n".getBytes("UTF-8");
        final int rows = 400_000;  // 21 MB, never whole in memory
        final XmlPullParser large = Xml.newPullParser();
        large.setInput(new InputStream() {
            private long at = -3;

            @Override
            public int read() {
                final long i = at++;
                if (i < 0) return "<a>".charAt((int) i + 3);
                if (i < (long) rows * row.length) return row[(int) (i % row.length)];
                final long end = i - (long) rows * row.length;
                return end < 4 ? "</a>".charAt((int) end) : -1;
            }
        }, null);
        int seen = 0;
        for (int e; (e = large.next()) != XmlPullParser.END_DOCUMENT;) if (e == XmlPullParser.START_TAG && large.getDepth() == 2) seen++;
        same(seen + ":" + large.getLineNumber(), rows + ":" + (rows + 1));
        // Entities of entities: 3 GB from a few lines.
        final StringBuilder laughs = new StringBuilder("<!DOCTYPE a [<!ENTITY l0 'lol'>");
        for (int i = 1; i < 10; i++) laughs.append("<!ENTITY l").append(i).append(" '").append(("&l" + (i - 1) + ";").repeat(10)).append("'>");
        fails(XmlPullParserException.class, () -> all(of(laughs + "]><a>&l9;</a>")));
        fails(XmlPullParserException.class, () -> all(of("<!DOCTYPE a [<!ENTITY e '&e;&e;'>]><a>&e;</a>")));
    }

    /** What a document points to is not fetched. */
    private static void network() throws Exception {
        try (ServerSocket server = new ServerSocket(0, 1, InetAddress.getByName("127.0.0.1"))) {
            final String at = "http://127.0.0.1:" + server.getLocalPort() + "/";
            final XmlPullParser p = of("<!DOCTYPE a SYSTEM '" + at + "dtd' [<!ENTITY e SYSTEM '" + at + "e'>]><a>x&e;&undeclared;y</a>");
            p.nextTag();
            same(p.nextText(), "xy");
            server.setSoTimeout(200);
            fails(SocketTimeoutException.class, server::accept);
        }
    }
}
