package axrb.test.platform;

import static axrb.test.platform.MainActivity.fails;
import static axrb.test.platform.MainActivity.same;

import android.content.Context;
import android.content.Intent;
import android.content.res.Resources;
import android.content.res.XmlResourceParser;
import android.os.Bundle;
import org.xmlpull.v1.XmlPullParser;
import org.xmlpull.v1.XmlPullParserException;

/** Intents and extras in an XML file of the app, as in the settings screens of AndroidX. */
final class Links {
    private Links() {}

    static void run(Context context) throws Exception {
        final Resources resources = context.getResources();
        try (XmlResourceParser xml = resources.getXml(R.xml.links)) {
            to(xml, "intent");
            final Intent full = Intent.parseIntent(resources, xml, xml);
            same(full.getAction() + " " + full.getData() + " " + full.getType() + " " + full.getIdentifier() + " " + full.getComponent().flattenToString(),
                    "android.intent.action.VIEW https://example.com/?a=1 text/html id com.example/com.example.Main");
            same(full.getCategories().size() + " " + full.hasCategory("first") + full.hasCategory("second"), "2 truetrue");
            final Bundle extras = full.getExtras();
            same(extras.size(), 5);
            same(extras.getCharSequence("text").toString() + " " + extras.getInt("number") + " " + extras.getBoolean("yes") + " " + extras.getFloat("half") + " "
                    + Integer.toHexString(extras.getInt("colour")), "a text -7 true 0.5 80102030");
            same(xml.getEventType() + " " + xml.getName(), XmlPullParser.END_TAG + " intent");

            to(xml, "intent");
            final Intent empty = Intent.parseIntent(resources, xml, xml);  // a package alone names no activity
            same(empty.getAction() + " " + empty.getData() + " " + empty.getComponent() + " " + empty.getExtras() + " " + empty.getCategories(), "null null null null null");

            to(xml, "extras");
            final Bundle bundle = new Bundle();
            resources.parseBundleExtras(xml, bundle);
            same(bundle.size() + " " + bundle.getInt("a") + " " + bundle.getCharSequence("b"), "2 1 4dp");  // text there, as the attribute takes no sizes

            for (int i = 0; i < 3; i++) {  // without a name, without a value, with a size
                to(xml, "extra");
                fails(XmlPullParserException.class, () -> resources.parseBundleExtra("extra", xml, bundle));
            }
            same(bundle.size(), 2);
        }
    }

    private static void to(XmlResourceParser xml, String tag) throws Exception {
        do {
            if (xml.next() == XmlPullParser.END_DOCUMENT) throw new AssertionError("no <" + tag + ">");
        } while (xml.getEventType() != XmlPullParser.START_TAG || !xml.getName().equals(tag));
    }
}
