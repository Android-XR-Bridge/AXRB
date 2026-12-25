package axrb.test.httpbody;

import android.app.Activity;
import android.os.Bundle;
import android.util.Log;
import java.io.InputStream;

/** The bodies HttpURLConnection gives (Bodies), over http and https. Each area reports "ok" or what went wrong. */
public class MainActivity extends Activity {
    @Override
    protected void onCreate(Bundle state) {
        super.onCreate(state);
        new Thread(() -> {
            try (InputStream key = getAssets().open("server.p12")) {
                Bodies.run(key, (name, result) -> Log.i("Test", "RESULT " + name + "=" + result));
            } catch (Exception e) {
                Log.e("Test", "setup", e);
            }
            runOnUiThread(this::finish);
        }).start();
    }
}
