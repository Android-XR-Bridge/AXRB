package android.util;

import java.io.IOException;
import java.io.InputStream;
import java.io.Reader;
import java.io.StringReader;
import java.io.UnsupportedEncodingException;
import javax.xml.parsers.ParserConfigurationException;
import javax.xml.parsers.SAXParserFactory;
import org.xml.sax.ContentHandler;
import org.xml.sax.InputSource;
import org.xml.sax.SAXException;
import org.xml.sax.XMLReader;
import org.xml.sax.helpers.DefaultHandler;
import org.xmlpull.v1.XmlPullParser;
import org.xmlpull.v1.XmlPullParserException;
import org.xmlpull.v1.XmlSerializer;

/** XML utilities. */
public class Xml {
    public static final String FEATURE_RELAXED = "http://xmlpull.org/v1/doc/features.html#relaxed";

    public enum Encoding {
        US_ASCII("US-ASCII"),
        UTF_8("UTF-8"),
        UTF_16("UTF-16"),
        ISO_8859_1("ISO-8859-1");

        final String mName;

        Encoding(String name) {
            mName = name;
        }
    }

    private Xml() {}

    /** The encoding of that name, UTF-8 for null. */
    public static Encoding findEncodingByName(String encodingName) throws UnsupportedEncodingException {
        if (encodingName == null) return Encoding.UTF_8;
        for (Encoding e : Encoding.values()) if (e.mName.equalsIgnoreCase(encodingName)) return e;
        throw new UnsupportedEncodingException(encodingName);
    }

    public static void parse(String xml, ContentHandler contentHandler) throws SAXException {
        try {
            parse(new StringReader(xml), contentHandler);
        } catch (IOException e) {
            throw new AssertionError(e);
        }
    }

    public static void parse(Reader in, ContentHandler contentHandler) throws IOException, SAXException {
        parse(new InputSource(in), contentHandler);
    }

    public static void parse(InputStream in, Encoding encoding, ContentHandler contentHandler) throws IOException, SAXException {
        final InputSource source = new InputSource(in);
        source.setEncoding(encoding.mName);
        parse(source, contentHandler);
    }

    private static void parse(InputSource source, ContentHandler contentHandler) throws IOException, SAXException {
        final XMLReader reader;
        try {
            final SAXParserFactory factory = SAXParserFactory.newDefaultInstance();
            factory.setNamespaceAware(true);
            reader = factory.newSAXParser().getXMLReader();
        } catch (ParserConfigurationException e) {
            throw new AssertionError(e);
        }
        // Android's parser reads the document and nothing that it refers to.
        reader.setFeature("http://xml.org/sax/features/external-general-entities", false);
        reader.setFeature("http://xml.org/sax/features/external-parameter-entities", false);
        reader.setFeature("http://apache.org/xml/features/nonvalidating/load-external-dtd", false);
        reader.setContentHandler(contentHandler);
        reader.setErrorHandler(new DefaultHandler());  // without one the JDK prints them as well
        reader.parse(source);
    }

    public static XmlPullParser newPullParser() {
        try {
            final XmlPullParser parser = new com.axrb.runtime.XmlTextParser();
            parser.setFeature(XmlPullParser.FEATURE_PROCESS_DOCDECL, true);
            parser.setFeature(XmlPullParser.FEATURE_PROCESS_NAMESPACES, true);
            return parser;
        } catch (XmlPullParserException e) {
            throw new AssertionError(e);
        }
    }

    public static XmlSerializer newSerializer() {
        return new com.axrb.runtime.XmlTextSerializer();
    }

    /** The attributes of the parser's current tag; compiled resource XML parsers are their own AttributeSet. */
    public static AttributeSet asAttributeSet(XmlPullParser parser) {
        if (parser instanceof AttributeSet) return (AttributeSet) parser;
        throw new UnsupportedOperationException("attribute sets of text XML parsers are not supported by this runtime");
    }
}
