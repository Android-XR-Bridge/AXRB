package axrb.test.platform;

import static axrb.test.platform.MainActivity.same;

import android.content.ContentResolver;
import android.content.ContentUris;
import android.content.Context;
import android.database.ContentObserver;
import android.database.Cursor;
import android.database.CursorWrapper;
import android.database.MatrixCursor;
import android.media.AudioManager;
import android.net.Uri;
import android.os.Handler;
import android.os.HandlerThread;
import android.os.Looper;
import android.provider.MediaStore;
import android.provider.Settings;
import java.util.Arrays;
import java.util.Collection;
import java.util.concurrent.LinkedBlockingQueue;
import java.util.concurrent.TimeUnit;

/** ContentObserver: who hears of which change, on which thread. */
final class Observers {
    private static final Uri BASE = Uri.parse("content://axrb.test.observed");

    private Observers() {}

    /** Writes down what it hears. */
    private static class Heard extends ContentObserver {
        final LinkedBlockingQueue<String> news = new LinkedBlockingQueue<>();
        volatile Thread thread;
        boolean self;

        Heard(Handler handler) {
            super(handler);
        }

        @Override
        public boolean deliverSelfNotifications() {
            return self;
        }

        @Override
        public void onChange(boolean selfChange, Uri uri) {
            thread = Thread.currentThread();
            news.add((selfChange ? "self " : "") + (uri == null ? null : uri.toString().replace(BASE.toString(), "")));
        }

        String next() throws InterruptedException {
            return news.poll(10, TimeUnit.SECONDS);
        }
    }

    static void run(Context context) throws Exception {
        final ContentResolver r = context.getContentResolver();
        final HandlerThread worker = new HandlerThread("observers");
        worker.start();
        final Handler handler = new Handler(worker.getLooper());
        final Heard with = new Heard(handler), without = new Heard(handler), last = new Heard(handler);
        r.registerContentObserver(Uri.withAppendedPath(BASE, "a/b"), true, with);
        r.registerContentObserver(Uri.withAppendedPath(BASE, "a/b"), false, without);
        r.registerContentObserver(BASE, true, last);  // hears of all: once it does, the others have
        final String[][] cases = {
            // what changed, flags, heard with descendants, without them
            {"/a/b", "0", "/a/b", "/a/b"},
            {"/a/b/c", "0", "/a/b/c", null},
            {"/a/b/c/4?x=y#z", "0", "/a/b/c/4?x=y#z", null},
            {"/a", "0", "/a", "/a"},
            {"", "0", "", ""},
            {"/a/bc", "0", null, null},
            {"/b", "0", null, null},
            {"/a/b?x", "0", "/a/b?x", "/a/b?x"},
            {"/a/b", "" + ContentResolver.NOTIFY_SKIP_NOTIFY_FOR_DESCENDANTS, null, "/a/b"},
            {"/a/b/c", "" + ContentResolver.NOTIFY_SKIP_NOTIFY_FOR_DESCENDANTS, "/a/b/c", null},
        };
        for (String[] c : cases) {
            r.notifyChange(Uri.parse(BASE + c[0]), null, Integer.parseInt(c[1]));
            r.notifyChange(Uri.parse(BASE + "/end"), null);
            for (String heard = last.next(); !"/end".equals(heard); heard = last.next()) same(heard, c[0]);
            same(c[0] + " " + c[1] + " " + with.news.poll() + " " + without.news.poll(), c[0] + " " + c[1] + " " + c[2] + " " + c[3]);
        }
        same(last.thread, worker);
        r.notifyChange(Uri.parse("content://axrb.test.other/a/b"), null);
        r.notifyChange(Uri.parse("content://0@axrb.test.observed/a/b"), null);
        same(with.next(), "content://0@axrb.test.observed/a/b");
        same(last.next(), "content://0@axrb.test.observed/a/b");
        without.news.clear();

        // One's own changes.
        r.notifyChange(Uri.parse(BASE + "/a/b/1"), with);
        same(last.next() + with.news.size(), "/a/b/10");
        with.self = true;
        r.notifyChange(Uri.parse(BASE + "/a/b/2"), with);
        same(with.next() + last.next(), "self /a/b/2/a/b/2");

        // Several at once, with flags.
        final LinkedBlockingQueue<String> all = new LinkedBlockingQueue<>();
        final ContentObserver many = new ContentObserver(handler) {
            @Override
            public void onChange(boolean selfChange, Collection<Uri> uris, int flags) {
                all.add(selfChange + " " + uris + " " + flags);
            }
        };
        r.registerContentObserver(Uri.parse(BASE + "/m"), true, many);
        r.registerContentObserver(Uri.parse(BASE + "/n"), true, many);
        r.notifyChange(Arrays.asList(Uri.parse(BASE + "/m/1"), Uri.parse(BASE + "/x"), Uri.parse(BASE + "/n/2")), null, ContentResolver.NOTIFY_INSERT);
        same(all.poll(10, TimeUnit.SECONDS), "false [" + BASE + "/m/1, " + BASE + "/n/2] 4");
        same(last.next() + last.next() + last.next(), "/m/1/x/n/2");

        // Not any more, of all its registrations.
        r.unregisterContentObserver(many);
        r.unregisterContentObserver(many);
        r.unregisterContentObserver(with);
        r.notifyChange(Uri.parse(BASE + "/m"), null);
        r.notifyChange(Uri.parse(BASE + "/n"), null);
        r.notifyChange(Uri.parse(BASE + "/a/b"), null);
        same(last.next() + last.next() + last.next() + all.size() + with.news.size() + without.next(), "/m/n/a/b00/a/b");

        // The main thread's; without a Handler: neither the caller's thread nor stopped by another's exception.
        final Heard main = new Heard(new Handler(Looper.getMainLooper())), none = new Heard(null);
        final ContentObserver broken = new ContentObserver(null) {
            @Override
            public void onChange(boolean selfChange) {
                throw new IllegalStateException("on purpose");
            }
        };
        for (ContentObserver o : new ContentObserver[] {broken, main, none}) r.registerContentObserver(Uri.parse(BASE + "/t"), false, o);
        for (int i = 0; i < 2; i++) {
            r.notifyChange(Uri.parse(BASE + "/t"), null);
            same(main.next() + none.next() + last.next(), "/t/t/t");
        }
        same(main.thread, Looper.getMainLooper().getThread());
        same(none.thread != null && none.thread != Thread.currentThread() && none.thread != main.thread, true);
        for (ContentObserver o : new ContentObserver[] {broken, main, none, without}) r.unregisterContentObserver(o);

        // Cursors pass on what happens at their address (list adapters and loaders wait for that).
        final MatrixCursor rows = new MatrixCursor(new String[] {"_id"});
        final Cursor cursor = new CursorWrapper(rows);
        final Heard adapter = new Heard(handler);
        cursor.setNotificationUri(r, Uri.parse(BASE + "/rows"));
        cursor.registerContentObserver(adapter);
        same(cursor.getNotificationUri() + " " + cursor.getNotificationUris(), BASE + "/rows [" + BASE + "/rows]");
        r.notifyChange(ContentUris.withAppendedId(cursor.getNotificationUri(), 5), null);
        same(adapter.next() + last.next(), "null/rows/5");
        cursor.setNotificationUris(r, Arrays.asList(Uri.parse(BASE + "/rows2"), Uri.parse(BASE + "/rows3")));
        for (int i = 1; i <= 3; i++) r.notifyChange(Uri.parse(BASE + "/rows" + (i > 1 ? i : "")), null);
        same(last.next() + last.next() + last.next() + adapter.next() + adapter.next(), "/rows/rows2/rows3nullnull");
        cursor.close();
        cursor.unregisterContentObserver(adapter);
        r.notifyChange(Uri.parse(BASE + "/rows2"), null);
        same(last.next() + adapter.news.size(), "/rows20");
        r.unregisterContentObserver(last);

        // What applications watch.
        final Heard settings = new Heard(handler);
        r.registerContentObserver(Settings.System.CONTENT_URI, true, settings);
        final AudioManager audio = (AudioManager) context.getSystemService(Context.AUDIO_SERVICE);
        final int volume = audio.getStreamVolume(AudioManager.STREAM_MUSIC);
        audio.setStreamVolume(AudioManager.STREAM_MUSIC, volume, 0);
        audio.setStreamVolume(AudioManager.STREAM_MUSIC, volume - 1, 0);
        same(settings.next(), "content://settings/system/volume_music_speaker");
        audio.setStreamVolume(AudioManager.STREAM_MUSIC, volume, 0);
        same(settings.next() + settings.news.size(), "content://settings/system/volume_music_speaker0");
        r.unregisterContentObserver(settings);
        for (Uri uri : new Uri[] {MediaStore.Images.Media.EXTERNAL_CONTENT_URI, MediaStore.Audio.Albums.INTERNAL_CONTENT_URI, MediaStore.Files.getContentUri("external"), Settings.Secure.getUriFor("x")}) {
            r.registerContentObserver(uri, true, settings);
        }
        r.unregisterContentObserver(settings);
        same(MediaStore.Images.Media.EXTERNAL_CONTENT_URI + " " + MediaStore.Video.Media.getContentUri("external", 7), "content://media/external/images/media content://media/external/video/media/7");
        same(ContentUris.parseId(Uri.parse(BASE + "/rows/12")) + ContentUris.parseId(BASE), 11L);
        same(ContentUris.removeId(Uri.parse(BASE + "/a%20b/12?c=d")).toString(), BASE + "/a%20b?c=d");
        MainActivity.fails(NumberFormatException.class, () -> ContentUris.parseId(Uri.parse(BASE + "/rows")));
        worker.quit();
    }
}
