package android.app;

import android.content.BroadcastReceiver;
import android.content.ComponentName;
import android.content.Context;
import android.content.Intent;
import android.content.IntentFilter;
import android.content.ServiceConnection;
import android.os.Bundle;
import android.os.Handler;
import android.os.IBinder;
import android.os.Looper;
import android.util.Log;
import java.util.ArrayList;
import java.util.HashMap;
import java.util.Iterator;
import java.util.concurrent.Executor;

/**
 * The app's own services and broadcasts. Everything runs in the app's process
 * and on its main thread, also what the manifest puts in a process of its own.
 * Other apps, and so their services and receivers, do not exist here.
 *
 * Runtime-internal (the activity manager's role on Android).
 */
final class LocalComponents {
    private static final String TAG = "LocalComponents";

    private static final class Registration {
        final BroadcastReceiver receiver;
        final IntentFilter filter;
        final Context context;
        final Handler handler;
        final String declared;  // the class of one in the manifest, which is made when it is needed

        Registration(BroadcastReceiver receiver, String declared, IntentFilter filter, Context context, Handler handler) {
            this.receiver = receiver;
            this.declared = declared;
            this.filter = filter;
            this.context = context;
            this.handler = handler;
        }
    }

    private static final class Binding {
        final ServiceConnection connection;
        final Executor executor;
        final int flags;
        boolean told;

        Binding(ServiceConnection connection, Executor executor, int flags) {
            this.connection = connection;
            this.executor = executor;
            this.flags = flags;
        }
    }

    private static final class Running {
        final ComponentName name;
        final ArrayList<Binding> bindings = new ArrayList<>();
        Service service;
        boolean started;
        boolean bound;      // onBind() was called
        boolean unbound;    // onUnbind() was, and asked for onRebind()
        IBinder binder;
        Intent bindIntent;
        int lastStartId;

        Running(ComponentName name) {
            this.name = name;
        }
    }

    private final ActivityThread mThread;
    private final Handler mMain = new Handler(Looper.getMainLooper());
    private final ArrayList<Registration> mReceivers = new ArrayList<>();
    // By class name; only the main thread creates and destroys the services.
    private final HashMap<String, Running> mServices = new HashMap<>();
    private final ArrayList<Binding> mConnections = new ArrayList<>();

    LocalComponents(ActivityThread thread) {
        mThread = thread;
    }

    private AppManifest manifest() {
        return ((ApplicationPackageManager) mThread.getApplication().getPackageManager()).manifest();
    }

    // --- broadcasts -----------------------------------------------------------------

    void register(Context context, BroadcastReceiver receiver, IntentFilter filter, Handler handler) {
        synchronized (mReceivers) {
            mReceivers.add(new Registration(receiver, null, new IntentFilter(filter), context, handler != null ? handler : mMain));
        }
    }

    void unregister(BroadcastReceiver receiver) {
        boolean found;
        synchronized (mReceivers) {
            found = mReceivers.removeIf(r -> r.receiver == receiver);
        }
        if (!found) throw new IllegalArgumentException("Receiver not registered: " + receiver);
    }

    private boolean registered(Registration r) {
        synchronized (mReceivers) {
            return mReceivers.contains(r);
        }
    }

    /** To every receiver, one after the other; `last` gets the outcome of an ordered one. */
    void broadcast(Context context, Intent intent, boolean ordered, BroadcastReceiver last, Handler lastHandler, int code, String data,
            Bundle extras) {
        final Intent sent = new Intent(intent);
        final ArrayList<Registration> targets = new ArrayList<>();
        final String self = context.getPackageName();
        final ComponentName component = sent.getComponent();
        final boolean forUs = component != null ? component.getPackageName().equals(self) : sent.getPackage() == null || sent.getPackage().equals(self);
        if (forUs) {
            if (component == null) {
                synchronized (mReceivers) {
                    for (Registration r : mReceivers) {
                        if (r.filter.match(sent.getAction(), sent.getType(), sent.getScheme(), sent.getData(), sent.getCategories(), TAG) >= 0) {
                            targets.add(r);
                        }
                    }
                }
            }
            // Android delivers to a receiver of the manifest when it is named, or its package is.
            if (component != null || sent.getPackage() != null) {
                for (AppManifest.Activity declared : manifest().receivers) {
                    if (!declared.info.enabled || !named(declared, sent, component)) continue;
                    final IntentFilter filter = declared.filters.isEmpty() ? new IntentFilter() : declared.filters.get(0);
                    targets.add(new Registration(null, declared.info.name, filter, mThread.getApplication(), mMain));
                }
            }
            targets.sort((a, b) -> Integer.compare(b.filter.getPriority(), a.filter.getPriority()));
        }
        final BroadcastReceiver.PendingResult state = new BroadcastReceiver.PendingResult(code, data, extras, ordered, null);
        if (!ordered) {
            for (Registration r : targets) r.handler.post(() -> receive(r, sent, state, null));
            return;
        }
        next(targets.iterator(), sent, state, last, lastHandler != null ? lastHandler : mMain, context);
    }

    private static boolean named(AppManifest.Activity declared, Intent intent, ComponentName component) {
        if (component != null) return declared.info.name.equals(component.getClassName());
        for (IntentFilter f : declared.filters) {
            if (f.match(intent.getAction(), intent.getType(), intent.getScheme(), intent.getData(), intent.getCategories(), TAG) >= 0) return true;
        }
        return false;
    }

    private void next(Iterator<Registration> targets, Intent intent, BroadcastReceiver.PendingResult state, BroadcastReceiver last,
            Handler lastHandler, Context context) {
        if (targets.hasNext() && !state.getAbortBroadcast()) {
            final Registration r = targets.next();
            r.handler.post(() -> receive(r, intent, state, after -> next(targets, intent, after, last, lastHandler, context)));
        } else if (last != null) {
            state.clearAbortBroadcast();
            lastHandler.post(() -> receive(new Registration(last, null, null, context, lastHandler), intent, state, null));
        }
    }

    private void receive(Registration r, Intent intent, BroadcastReceiver.PendingResult state,
            java.util.function.Consumer<BroadcastReceiver.PendingResult> then) {
        BroadcastReceiver receiver = r.receiver;
        if (receiver == null) {
            try {
                receiver = (BroadcastReceiver) r.context.getClassLoader().loadClass(r.declared).getDeclaredConstructor().newInstance();
            } catch (ReflectiveOperationException | LinkageError | ClassCastException e) {
                Log.w(TAG, "cannot create receiver " + r.declared, e);
            }
        } else if (r.filter != null && !registered(r)) {
            receiver = null;  // Unregistered since.
        }
        if (receiver == null) {
            if (then != null) then.accept(state);
            return;
        }
        final BroadcastReceiver.PendingResult[] self = new BroadcastReceiver.PendingResult[1];
        self[0] = new BroadcastReceiver.PendingResult(state.getResultCode(), state.getResultData(), state.getResultExtras(false), then != null, () -> {
            if (then != null) then.accept(self[0]);
        });
        receiver.setPendingResult(self[0]);
        receiver.onReceive(r.context, new Intent(intent));
        // Not taken by goAsync(): done.
        if (receiver.getPendingResult() == self[0]) {
            receiver.setPendingResult(null);
            self[0].finish();
        }
    }

    // --- services -------------------------------------------------------------------

    /** The app's service an intent asks for, null if it has none. */
    private ComponentName resolve(Intent intent) {
        final String self = mThread.getApplication().getPackageName();
        final android.content.pm.ServiceInfo info = manifest().resolveService(intent);
        return info != null ? new ComponentName(self, info.name) : null;
    }

    /** Main thread. */
    private Running run(ComponentName name) {
        Running r;
        synchronized (mServices) {
            r = mServices.computeIfAbsent(name.getClassName(), n -> new Running(name));
        }
        if (r.service != null) return r;
        try {
            final Service service = (Service) mThread.getApplication().getClassLoader().loadClass(name.getClassName())
                    .getDeclaredConstructor().newInstance();
            final ContextImpl base = mThread.createContext();
            base.mOuter = service;
            service.attach(base, mThread.getApplication(), name.getClassName(), this);
            r.service = service;
            service.onCreate();
        } catch (ReflectiveOperationException | LinkageError | ClassCastException e) {
            Log.e(TAG, "Unable to create service " + name.getClassName(), e);
        }
        return r;
    }

    void configurationChanged(android.content.res.Configuration config) {
        final ArrayList<Running> all;
        synchronized (mServices) {
            all = new ArrayList<>(mServices.values());
        }
        for (Running r : all) {
            if (r.service != null) r.service.onConfigurationChanged(config);
        }
    }

    ComponentName start(Intent intent) {
        final ComponentName name = resolve(intent);
        if (name == null) {
            Log.w(TAG, "Unable to start service " + intent + ": not found");
            return null;
        }
        final Intent sent = new Intent(intent);
        mMain.post(() -> {
            final Running r = run(name);
            if (r.service == null) return;
            r.started = true;
            final int how = r.service.onStartCommand(sent, 0, ++r.lastStartId);
            if (how != Service.START_STICKY && how != Service.START_NOT_STICKY && how != Service.START_REDELIVER_INTENT
                    && how != Service.START_STICKY_COMPATIBILITY) {
                throw new IllegalArgumentException("Unknown service start result: " + how);
            }
            QueuedWork.waitToFinish();
        });
        return name;
    }

    boolean stop(Intent intent) {
        final ComponentName name = resolve(intent);
        if (name == null) return false;
        final boolean running;
        synchronized (mServices) {
            running = mServices.containsKey(name.getClassName());
        }
        mMain.post(() -> stopNow(name.getClassName()));
        return running;
    }

    private void stopNow(String className) {
        final Running r;
        synchronized (mServices) {
            r = mServices.get(className);
        }
        if (r == null) return;
        r.started = false;
        endIfUnused(r);
    }

    /** stopSelf(): unless it was started again since `startId` (-1: whatever came since). */
    boolean stopSelf(Service service, int startId) {
        final Running r = find(service);
        if (r == null || startId >= 0 && startId != r.lastStartId) return false;
        mMain.post(() -> {
            if (startId >= 0 && startId != r.lastStartId) return;
            r.started = false;
            endIfUnused(r);
        });
        return true;
    }

    private Running find(Service service) {
        synchronized (mServices) {
            for (Running r : mServices.values()) if (r.service == service) return r;
        }
        return null;
    }

    private void endIfUnused(Running r) {
        if (r.started) return;
        for (Binding b : r.bindings) if ((b.flags & Context.BIND_AUTO_CREATE) != 0) return;
        synchronized (mServices) {
            if (mServices.get(r.name.getClassName()) != r) return;
            mServices.remove(r.name.getClassName());
        }
        // Whoever was bound without keeping it alive loses it.
        for (Binding b : r.bindings) b.executor.execute(() -> b.connection.onServiceDisconnected(r.name));
        r.bindings.clear();
        if (r.service != null) r.service.onDestroy();
        QueuedWork.waitToFinish();
    }

    boolean bind(Intent intent, ServiceConnection connection, int flags, Executor executor) {
        if (connection == null) throw new IllegalArgumentException("connection is null");
        final ComponentName name = resolve(intent);
        if (name == null) {
            Log.w(TAG, "bindService(" + intent + "): no such service here");
            return false;
        }
        final Intent sent = new Intent(intent);
        final Binding binding = new Binding(connection, executor != null ? executor : mMain::post, flags);
        synchronized (mConnections) {
            mConnections.add(binding);
        }
        mMain.post(() -> {
            synchronized (mConnections) {
                if (!mConnections.contains(binding)) return;  // Unbound since.
            }
            final Running r;
            if ((flags & Context.BIND_AUTO_CREATE) != 0) {
                r = run(name);
            } else {
                synchronized (mServices) {
                    r = mServices.computeIfAbsent(name.getClassName(), n -> new Running(name));
                }
            }
            r.bindings.add(binding);
            if (r.service == null) return;
            if (!r.bound) {
                r.bound = true;
                r.bindIntent = sent;
                r.binder = r.service.onBind(sent);
            } else if (r.unbound) {
                r.unbound = false;
                r.service.onRebind(r.bindIntent);
            }
            for (Binding b : r.bindings) {
                if (b.told) continue;
                b.told = true;
                b.executor.execute(() -> {
                    if (r.binder != null) {
                        b.connection.onServiceConnected(r.name, r.binder);
                    } else {
                        b.connection.onNullBinding(r.name);
                    }
                });
            }
        });
        return true;
    }

    void unbind(ServiceConnection connection) {
        final ArrayList<Binding> ended = new ArrayList<>();
        synchronized (mConnections) {
            for (Iterator<Binding> i = mConnections.iterator(); i.hasNext();) {
                final Binding b = i.next();
                if (b.connection != connection) continue;
                ended.add(b);
                i.remove();
            }
        }
        if (ended.isEmpty()) throw new IllegalArgumentException("Service not registered: " + connection);
        mMain.post(() -> {
            final ArrayList<Running> all;
            synchronized (mServices) {
                all = new ArrayList<>(mServices.values());
            }
            for (Running r : all) {
                if (!r.bindings.removeAll(ended)) continue;
                if (r.bindings.isEmpty() && r.service != null && r.bound && !r.unbound) r.unbound = r.service.onUnbind(r.bindIntent);
                endIfUnused(r);
            }
        });
    }
}
