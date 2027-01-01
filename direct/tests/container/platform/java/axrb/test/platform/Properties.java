package axrb.test.platform;

import static axrb.test.platform.MainActivity.fails;
import static axrb.test.platform.MainActivity.same;

import android.content.ComponentName;
import android.content.Context;
import android.content.pm.PackageManager;
import android.content.pm.PackageManager.NameNotFoundException;
import android.content.pm.PackageManager.Property;
import android.os.Parcel;

/** The manifest's property tags. Libraries ask for ones that are not there, and count on the exception. */
final class Properties {
    private Properties() {}

    static void read(Context context) throws Exception {
        final PackageManager manager = context.getPackageManager();
        final String own = context.getPackageName();
        fails(NameNotFoundException.class, () -> manager.getProperty("not.there", own));
        fails(NameNotFoundException.class, () -> manager.getProperty("axrb.test.ON", "not.there"));
        fails(NameNotFoundException.class, () -> manager.getProperty("axrb.test.NUMBER", own)); // the service's

        same(all(manager.getProperty("axrb.test.ON", own)), "true true/0.0 false/0 false/0 false/null false/null");
        same(all(manager.getProperty("axrb.test.HALF", own)), "false false/0.5 true/0 false/0 false/null false/null");
        same(all(manager.getProperty("axrb.test.WORDS", own)), "false false/0.0 false/0 false/0 false/the application's true/null");
        same(all(manager.getProperty("axrb.test.PICTURE", own)), "false false/0.0 false/0 false/" + android.R.drawable.ic_menu_help + " true/null false/null");

        final ComponentName worker = new ComponentName(context, Worker.class);
        same(all(manager.getProperty("axrb.test.NUMBER", worker)), "false false/0.0 false/12 true/0 false/null false/" + Worker.class.getName());
        same(manager.getProperty("axrb.test.WORDS", new ComponentName(context, MainActivity.class)).getString(), "the activity's");
        fails(NameNotFoundException.class, () -> manager.getProperty("axrb.test.ON", worker));

        final Parcel parcel = Parcel.obtain();
        final Property number = manager.getProperty("axrb.test.NUMBER", worker);
        parcel.writeParcelable(number, 0);
        parcel.setDataPosition(0);
        final Property read = parcel.readParcelable(Properties.class.getClassLoader());
        same(all(read), all(number));
        same(read.getName() + read.getPackageName(), "axrb.test.NUMBER" + own);
        parcel.recycle();
    }

    private static String all(Property p) {
        return p.getBoolean() + " " + p.isBoolean() + "/" + p.getFloat() + " " + p.isFloat() + "/" + p.getInteger() + " " + p.isInteger()
                + "/" + p.getResourceId() + " " + p.isResourceId() + "/" + p.getString() + " " + p.isString() + "/" + p.getClassName();
    }
}
