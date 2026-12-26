package org.xmlpull.v1;

import com.axrb.runtime.XmlTextParser;
import com.axrb.runtime.XmlTextSerializer;
import java.util.ArrayList;
import java.util.HashMap;
import java.util.Map;

/** Makes the platform's own parsers and serializers, as on Android, whatever class names are asked for. */
@SuppressWarnings("rawtypes")
public class XmlPullParserFactory {
    public static final String PROPERTY_NAME = "org.xmlpull.v1.XmlPullParserFactory";

    protected ArrayList parserClasses;
    protected ArrayList serializerClasses;
    protected String classNamesLocation;
    protected HashMap<String, Boolean> features = new HashMap<>();

    protected XmlPullParserFactory() {}

    public static XmlPullParserFactory newInstance() throws XmlPullParserException {
        return new XmlPullParserFactory();
    }

    public static XmlPullParserFactory newInstance(String unused, Class unused2) throws XmlPullParserException {
        return newInstance();
    }

    public void setFeature(String name, boolean state) throws XmlPullParserException {
        features.put(name, state);
    }

    public boolean getFeature(String name) {
        return features.getOrDefault(name, false);
    }

    public void setNamespaceAware(boolean awareness) {
        features.put(XmlPullParser.FEATURE_PROCESS_NAMESPACES, awareness);
    }

    public boolean isNamespaceAware() {
        return getFeature(XmlPullParser.FEATURE_PROCESS_NAMESPACES);
    }

    public void setValidating(boolean validating) {
        features.put(XmlPullParser.FEATURE_VALIDATION, validating);
    }

    public boolean isValidating() {
        return getFeature(XmlPullParser.FEATURE_VALIDATION);
    }

    /** Throws if the parser does not have what was asked for, such as validation. */
    public XmlPullParser newPullParser() throws XmlPullParserException {
        final XmlPullParser parser = new XmlTextParser();
        for (Map.Entry<String, Boolean> e : features.entrySet()) if (e.getValue()) parser.setFeature(e.getKey(), true);
        return parser;
    }

    public XmlSerializer newSerializer() throws XmlPullParserException {
        return new XmlTextSerializer();
    }
}
