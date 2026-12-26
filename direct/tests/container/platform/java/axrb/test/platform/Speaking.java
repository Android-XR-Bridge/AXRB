package axrb.test.platform;

import static axrb.test.platform.MainActivity.same;

import android.app.Service;
import android.content.ComponentName;
import android.content.Context;
import android.content.Intent;
import android.content.ServiceConnection;
import android.os.Binder;
import android.os.Bundle;
import android.os.Handler;
import android.os.IBinder;
import android.os.Looper;
import android.os.Message;
import android.os.Messenger;
import android.os.Parcel;
import android.os.RemoteException;
import java.util.concurrent.BlockingQueue;
import java.util.concurrent.LinkedBlockingQueue;
import java.util.concurrent.TimeUnit;

/** A service that is spoken to with Messengers, the way Android's guide to bound services shows it. */
public class Speaking extends Service {
    private Messenger messenger;

    @Override
    public void onCreate() {
        messenger = new Messenger(new Handler(Looper.getMainLooper()) {
            @Override
            public void handleMessage(Message message) {
                final Message answer = Message.obtain(null, message.what + 1, message.arg1 * 2, 0);
                answer.getData().putString("word", message.getData().getString("word") + "!");
                try {
                    message.replyTo.send(answer);
                } catch (RemoteException e) {
                    throw new RuntimeException(e);
                }
            }
        });
    }

    @Override
    public IBinder onBind(Intent intent) {
        return messenger.getBinder();
    }

    static void run(Context context) throws Exception {
        final BlockingQueue<String> answers = new LinkedBlockingQueue<>();
        final BlockingQueue<IBinder> bound = new LinkedBlockingQueue<>();
        final Handler here = new Handler(Looper.getMainLooper()) {
            @Override
            public void handleMessage(Message message) {
                answers.add(message.what + " " + message.arg1 + " " + message.getData().getString("word"));
            }
        };
        final Messenger mine = new Messenger(here);
        final ServiceConnection connection = new ServiceConnection() {
            @Override
            public void onServiceConnected(ComponentName name, IBinder service) {
                bound.add(service);
            }

            @Override
            public void onServiceDisconnected(ComponentName name) {}
        };
        same(context.bindService(new Intent(context, Speaking.class), connection, BIND_AUTO_CREATE), true);
        final IBinder binder = bound.poll(5, TimeUnit.SECONDS);
        same(binder != null, true);
        final Messenger service = new Messenger(binder);
        final Message question = Message.obtain(null, 5, 21, 0);
        question.replyTo = mine;
        question.getData().putString("word", "hello");
        service.send(question);
        same(answers.poll(5, TimeUnit.SECONDS), "6 42 hello!");
        context.unbindService(connection);

        // All Messengers to one handler are the same one, whichever way they came.
        same(mine.getBinder() == new Messenger(here).getBinder(), true);
        same(new Messenger(here), mine);
        same(new Messenger(mine.getBinder()), mine);
        same(new Messenger(mine.getBinder()).hashCode(), mine.hashCode());
        same(mine.equals(service), false);
        same(mine.getBinder().isBinderAlive() && mine.getBinder().pingBinder(), true);

        // In an intent, in a Parcel, and as the answer address of a message in one.
        final Bundle extras = new Bundle();
        extras.putParcelable("messenger", mine);
        final Message message = Message.obtain(null, 7, 8, 0);
        message.replyTo = mine;
        final Parcel p = Parcel.obtain();
        p.writeBundle(extras);
        p.writeParcelable(message, 0);
        Messenger.writeMessengerOrNullToParcel(null, p);
        Messenger.writeMessengerOrNullToParcel(mine, p);
        p.writeInt(1234);
        p.setDataPosition(0);
        final Messenger sent = p.readBundle(context.getClassLoader()).getParcelable("messenger");
        same(sent, mine);
        final Message back = p.readParcelable(context.getClassLoader());
        same(back.what + " " + back.arg1, "7 8");
        same(back.replyTo, mine);
        same(Messenger.readMessengerOrNullFromParcel(p), null);
        same(Messenger.readMessengerOrNullFromParcel(p), mine);
        same(p.readInt(), 1234);
        p.recycle();
        sent.send(Message.obtain(null, 9, 1, 0));
        same(answers.poll(5, TimeUnit.SECONDS), "9 1 null");

        // A binder that is no Messenger's: sending tells so.
        try {
            new Messenger(new Binder()).send(Message.obtain());
            same("sent", "refused");
        } catch (RemoteException expected) {
            // The caller has to handle this one in any case.
        }
    }
}
