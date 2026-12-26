package axrb.test.platform;

import static axrb.test.platform.MainActivity.fails;
import static axrb.test.platform.MainActivity.same;

import android.content.ClipData;
import android.content.Context;
import android.content.Intent;
import android.content.pm.PackageManager;
import android.content.pm.ResolveInfo;
import android.graphics.Rect;
import android.net.Uri;
import android.os.Parcel;
import java.net.URISyntaxException;

/** What an intent carries besides its action and data, and how it is written as a URI. */
final class Intents {
    private static Intent full(Context context) {
        final Intent intent = new Intent(Intent.ACTION_SEND, Uri.parse("http://host/path?q=1#part"), context, MainActivity.class);
        intent.setIdentifier("id");
        intent.setSourceBounds(new Rect(1, 2, 3, 4));
        intent.setClipData(new ClipData("label", new String[] {"text/plain"}, new ClipData.Item("clip")));
        intent.getClipData().addItem(new ClipData.Item(Uri.parse("content://a/1")));
        intent.setSelector(new Intent("selected").addCategory("category").putExtra("inner", 1));
        intent.setFlags(Intent.FLAG_ACTIVITY_NEW_TASK | Intent.FLAG_GRANT_READ_URI_PERMISSION);
        return intent.putExtra("text", "a b;").putExtra("count", 5).putExtra("long", 1L << 40).putExtra("yes", true).putExtra("half", 0.5f);
    }

    private static String carried(Intent i) {
        final ClipData clip = i.getClipData();
        return i.getSourceBounds() + " " + (clip == null ? null : clip.getDescription().getLabel() + " " + clip.getItemCount() + " "
                + clip.getItemAt(0).getText() + " " + clip.getItemAt(1).getUri()) + " " + (i.getSelector() == null ? null
                : i.getSelector().getAction() + i.getSelector().getCategories() + i.getSelector().getIntExtra("inner", 0)) + " " + i.getIdentifier();
    }

    static void copies(Context context) {
        final Intent intent = full(context);
        final String all = "Rect(1, 2 - 3, 4) label 2 clip content://a/1 selected[category]1 id";
        same(carried(intent), all);
        final Intent copy = new Intent(intent);
        same(carried(copy), all);
        same(carried((Intent) intent.clone()), all);
        // A copy has its own objects.
        copy.getSourceBounds().left = 9;
        copy.getSelector().setAction("other");
        copy.getClipData().addItem(new ClipData.Item("more"));
        same(carried(intent), all);

        final Parcel parcel = Parcel.obtain();
        parcel.writeParcelable(intent, 0);
        parcel.writeParcelable(new Intent("plain"), 0);
        parcel.setDataPosition(0);
        final Intent read = parcel.readParcelable(Intents.class.getClassLoader());
        same(carried(read), all);
        same(carried(parcel.readParcelable(Intents.class.getClassLoader())), "null null null null");
        parcel.recycle();
        same(read.filterEquals(intent), true);

        same(carried(intent.cloneFilter()), "null null null id");
        same(intent.cloneFilter().filterEquals(intent), true);

        final Intent filled = new Intent("mine");
        same(filled.fillIn(intent, 0), Intent.FILL_IN_DATA | Intent.FILL_IN_CLIP_DATA | Intent.FILL_IN_SOURCE_BOUNDS | Intent.FILL_IN_IDENTIFIER);
        same(filled.getSelector(), null);
        filled.fillIn(intent, Intent.FILL_IN_SELECTOR);
        same(filled.getAction() + " " + carried(filled), "mine " + all);

        fails(IllegalArgumentException.class, () -> intent.setPackage("package"));
        fails(IllegalArgumentException.class, () -> intent.setSelector(intent));
        fails(IllegalArgumentException.class, () -> new Intent().setPackage("package").setSelector(new Intent()));
        final Intent browser = Intent.makeMainSelectorActivity(Intent.ACTION_MAIN, Intent.CATEGORY_APP_BROWSER);
        same(browser.getAction() + browser.getCategories() + browser.getSelector().getCategories(),
                "android.intent.action.MAIN[android.intent.category.LAUNCHER][android.intent.category.APP_BROWSER]");

        // The selector is what finds the activity.
        final PackageManager pm = context.getPackageManager();
        same(pm.queryIntentActivities(new Intent(Intent.ACTION_MAIN).addCategory(Intent.CATEGORY_LAUNCHER), 0).size(), 1);
        for (ResolveInfo found : pm.queryIntentActivities(browser, 0)) same(found.activityInfo.packageName.equals(context.getPackageName()), false);
        final Intent chosen = new Intent("nobody");
        same(pm.queryIntentActivities(chosen, 0).size(), 0);
        chosen.setSelector(new Intent(context, MainActivity.class));
        same(chosen.resolveActivity(pm).getClassName(), MainActivity.class.getName());

        // The chooser hands on the right to read what is sent.
        final Intent image = new Intent(Intent.ACTION_SEND).setDataAndType(Uri.parse("content://a/1"), "image/png");
        same(Intent.createChooser(image, "title").getClipData(), null);
        final Intent chooser = Intent.createChooser(image.addFlags(Intent.FLAG_GRANT_READ_URI_PERMISSION), "title");
        same(chooser.getClipData().getItemAt(0).getUri() + " " + chooser.getFlags(), "content://a/1 1");
    }

    static void uris(Context context) throws Exception {
        final Intent intent = full(context);
        for (int form : new int[] {0, Intent.URI_INTENT_SCHEME}) {
            final Intent read = Intent.parseUri(intent.toUri(form), form | Intent.URI_ALLOW_UNSAFE);
            same(read.filterEquals(intent) + " " + read.getSourceBounds() + " " + read.getFlags() + " " + read.getSelector().getAction()
                    + read.getSelector().getIntExtra("inner", 0), "true Rect(1, 2 - 3, 4) " + intent.getFlags() + " selected1");
            same(read.getStringExtra("text") + read.getIntExtra("count", 0) + read.getLongExtra("long", 0) + read.getBooleanExtra("yes", false)
                    + read.getFloatExtra("half", 0), "a b;51099511627776true0.5");
        }
        same(new Intent(Intent.ACTION_VIEW, Uri.parse("http://host/")).toUri(0), "http://host/");
        same(new Intent("act").putExtra("n", 1).toUri(Intent.URI_INTENT_SCHEME), "intent:#Intent;action=act;i.n=1;end");

        // A link on a web page: no rights to read data come from there.
        final Intent link = Intent.parseUri("intent://scan/#Intent;scheme=zxing;package=com.example;launchFlags=0x10000001;"
                + "S.browser_fallback_url=http%3A%2F%2Fexample.com;end", Intent.URI_INTENT_SCHEME);
        same(link.getAction() + " " + link.getData() + " " + link.getPackage() + " " + Integer.toHexString(link.getFlags()),
                "android.intent.action.VIEW zxing://scan/ com.example 10000000");
        same(link.getStringExtra("browser_fallback_url"), "http://example.com");
        same(Intent.parseUri("http://host/#part", Intent.URI_INTENT_SCHEME).getDataString(), "http://host/#part");

        final Intent app = Intent.parseUri("android-app://com.example/http/host/path?q=1", Intent.URI_ANDROID_APP_SCHEME);
        same(app.getPackage() + " " + app.getData() + " " + app.getAction(), "com.example http://host/path?q=1 android.intent.action.VIEW");
        same(app.toUri(Intent.URI_ANDROID_APP_SCHEME), "android-app://com.example/http/host/path?q=1");
        same(Intent.parseUri("android-app://com.example", 0).getAction(), Intent.ACTION_MAIN);
        fails(URISyntaxException.class, () -> Intent.parseUri("http://host/#Intent;action=x", 0));
        fails(URISyntaxException.class, () -> Intent.parseUri("http://host/#Intent;x.y=1;end", 0));
        fails(IllegalArgumentException.class, () -> new Intent("a").toUri(Intent.URI_ANDROID_APP_SCHEME));
    }
}
