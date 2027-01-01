package android.accounts;

import android.app.Activity;
import android.content.Context;
import android.os.Bundle;
import android.os.Handler;
import android.os.Looper;
import java.io.IOException;
import java.util.concurrent.TimeUnit;

/**
 * There are no accounts and no authenticators on this device. Queries return
 * nothing, and requests that need an authenticator fail with
 * AuthenticatorException as they do on Android when no authenticator handles
 * the account type.
 */
public class AccountManager {
    public static final int ERROR_CODE_REMOTE_EXCEPTION = 1;
    public static final int ERROR_CODE_NETWORK_ERROR = 3;
    public static final int ERROR_CODE_CANCELED = 4;
    public static final int ERROR_CODE_INVALID_RESPONSE = 5;
    public static final int ERROR_CODE_UNSUPPORTED_OPERATION = 6;
    public static final int ERROR_CODE_BAD_ARGUMENTS = 7;
    public static final int ERROR_CODE_BAD_REQUEST = 8;
    public static final int ERROR_CODE_BAD_AUTHENTICATION = 9;

    public static final String KEY_ACCOUNTS = "accounts";
    public static final String KEY_AUTHENTICATOR_TYPES = "authenticator_types";
    public static final String KEY_USERDATA = "userdata";
    public static final String KEY_AUTHTOKEN = "authtoken";
    public static final String KEY_PASSWORD = "password";
    public static final String KEY_ACCOUNT_NAME = "authAccount";
    public static final String KEY_ACCOUNT_TYPE = "accountType";
    public static final String KEY_ERROR_CODE = "errorCode";
    public static final String KEY_ERROR_MESSAGE = "errorMessage";
    public static final String KEY_INTENT = "intent";
    public static final String KEY_BOOLEAN_RESULT = "booleanResult";
    public static final String KEY_ACCOUNT_AUTHENTICATOR_RESPONSE = "accountAuthenticatorResponse";
    public static final String KEY_ACCOUNT_MANAGER_RESPONSE = "accountManagerResponse";
    public static final String KEY_AUTH_FAILED_MESSAGE = "authFailedMessage";
    public static final String KEY_AUTH_TOKEN_LABEL = "authTokenLabelKey";
    public static final String KEY_CALLER_UID = "callerUid";
    public static final String KEY_CALLER_PID = "callerPid";
    public static final String KEY_ANDROID_PACKAGE_NAME = "androidPackageName";
    public static final String KEY_NOTIFY_ON_FAILURE = "notifyOnAuthFailure";
    public static final String KEY_LAST_AUTHENTICATED_TIME = "lastAuthenticatedTime";
    public static final String ACTION_AUTHENTICATOR_INTENT = "android.accounts.AccountAuthenticator";
    public static final String AUTHENTICATOR_META_DATA_NAME = "android.accounts.AccountAuthenticator";
    public static final String AUTHENTICATOR_ATTRIBUTES_NAME = "account-authenticator";
    public static final String LOGIN_ACCOUNTS_CHANGED_ACTION = "android.accounts.LOGIN_ACCOUNTS_CHANGED";
    public static final String ACTION_ACCOUNT_REMOVED = "android.accounts.action.ACCOUNT_REMOVED";
    public static final String PACKAGE_NAME_KEY_LEGACY_VISIBLE = "android:accounts:key_legacy_visible";
    public static final String PACKAGE_NAME_KEY_LEGACY_NOT_VISIBLE = "android:accounts:key_legacy_not_visible";
    public static final int VISIBILITY_UNDEFINED = 0;
    public static final int VISIBILITY_VISIBLE = 1;
    public static final int VISIBILITY_USER_MANAGED_VISIBLE = 2;
    public static final int VISIBILITY_NOT_VISIBLE = 3;
    public static final int VISIBILITY_USER_MANAGED_NOT_VISIBLE = 4;

    private static final Account[] NO_ACCOUNTS = new Account[0];

    private final Context mContext;

    public AccountManager(Context context) {
        mContext = context;
    }

    public static AccountManager get(Context context) {
        if (context == null) throw new IllegalArgumentException("context is null");
        return (AccountManager) context.getSystemService(Context.ACCOUNT_SERVICE);
    }

    public Account[] getAccounts() {
        return NO_ACCOUNTS;
    }

    public Account[] getAccountsByType(String type) {
        return NO_ACCOUNTS;
    }

    public Account[] getAccountsByTypeForPackage(String type, String packageName) {
        return NO_ACCOUNTS;
    }

    public String getPassword(Account account) {
        requireAccount(account);
        return null;
    }

    public String getUserData(Account account, String key) {
        requireAccount(account);
        return null;
    }

    public String peekAuthToken(Account account, String authTokenType) {
        requireAccount(account);
        return null;
    }

    public void invalidateAuthToken(String accountType, String authToken) {
        if (accountType == null) throw new IllegalArgumentException("accountType is null");
    }

    public boolean addAccountExplicitly(Account account, String password, Bundle userdata) {
        requireAccount(account);
        return false; // no authenticator owns the type
    }

    public boolean removeAccountExplicitly(Account account) {
        requireAccount(account);
        return false;
    }

    public void setPassword(Account account, String password) {
        requireAccount(account);
    }

    public void clearPassword(Account account) {
        requireAccount(account);
    }

    public void setUserData(Account account, String key, String value) {
        requireAccount(account);
    }

    public void setAuthToken(Account account, String authTokenType, String authToken) {
        requireAccount(account);
    }

    public void addOnAccountsUpdatedListener(final OnAccountsUpdateListener listener, Handler handler,
            boolean updateImmediately) {
        if (listener == null) throw new IllegalArgumentException("the listener is null");
        if (updateImmediately) {
            post(handler, new Runnable() {
                public void run() {
                    listener.onAccountsUpdated(NO_ACCOUNTS);
                }
            });
        }
    }

    public void removeOnAccountsUpdatedListener(OnAccountsUpdateListener listener) {
        if (listener == null) throw new IllegalArgumentException("listener is null");
    }

    public AccountManagerFuture<Account[]> getAccountsByTypeAndFeatures(String type, String[] features,
            AccountManagerCallback<Account[]> callback, Handler handler) {
        if (type == null) throw new IllegalArgumentException("type is null");
        return done(NO_ACCOUNTS, null, callback, handler);
    }

    public AccountManagerFuture<Boolean> hasFeatures(Account account, String[] features,
            AccountManagerCallback<Boolean> callback, Handler handler) {
        requireAccount(account);
        return done(null, noAuthenticator(account.type), callback, handler);
    }

    public AccountManagerFuture<Bundle> getAuthToken(Account account, String authTokenType, Bundle options,
            Activity activity, AccountManagerCallback<Bundle> callback, Handler handler) {
        requireAccount(account);
        return done(null, noAuthenticator(account.type), callback, handler);
    }

    public AccountManagerFuture<Bundle> getAuthToken(Account account, String authTokenType, Bundle options,
            boolean notifyAuthFailure, AccountManagerCallback<Bundle> callback, Handler handler) {
        requireAccount(account);
        return done(null, noAuthenticator(account.type), callback, handler);
    }

    @Deprecated
    public AccountManagerFuture<Bundle> getAuthToken(Account account, String authTokenType,
            boolean notifyAuthFailure, AccountManagerCallback<Bundle> callback, Handler handler) {
        return getAuthToken(account, authTokenType, null, notifyAuthFailure, callback, handler);
    }

    public AccountManagerFuture<Bundle> getAuthTokenByFeatures(String accountType, String authTokenType,
            String[] features, Activity activity, Bundle addAccountOptions, Bundle getAuthTokenOptions,
            AccountManagerCallback<Bundle> callback, Handler handler) {
        if (accountType == null) throw new IllegalArgumentException("account type is null");
        return done(null, noAuthenticator(accountType), callback, handler);
    }

    public String blockingGetAuthToken(Account account, String authTokenType, boolean notifyAuthFailure)
            throws OperationCanceledException, IOException, AuthenticatorException {
        requireAccount(account);
        throw noAuthenticator(account.type);
    }

    public AccountManagerFuture<Bundle> addAccount(String accountType, String authTokenType,
            String[] requiredFeatures, Bundle addAccountOptions, Activity activity,
            AccountManagerCallback<Bundle> callback, Handler handler) {
        if (accountType == null) throw new IllegalArgumentException("accountType is null");
        return done(null, noAuthenticator(accountType), callback, handler);
    }

    public AccountManagerFuture<Bundle> removeAccount(Account account, Activity activity,
            AccountManagerCallback<Bundle> callback, Handler handler) {
        requireAccount(account);
        return done(null, noAuthenticator(account.type), callback, handler);
    }

    @Deprecated
    public AccountManagerFuture<Boolean> removeAccount(Account account, AccountManagerCallback<Boolean> callback,
            Handler handler) {
        requireAccount(account);
        return done(null, noAuthenticator(account.type), callback, handler);
    }

    public AccountManagerFuture<Bundle> confirmCredentials(Account account, Bundle options, Activity activity,
            AccountManagerCallback<Bundle> callback, Handler handler) {
        requireAccount(account);
        return done(null, noAuthenticator(account.type), callback, handler);
    }

    public AccountManagerFuture<Bundle> updateCredentials(Account account, String authTokenType, Bundle options,
            Activity activity, AccountManagerCallback<Bundle> callback, Handler handler) {
        requireAccount(account);
        return done(null, noAuthenticator(account.type), callback, handler);
    }

    private static void requireAccount(Account account) {
        if (account == null) throw new IllegalArgumentException("account is null");
    }

    private static AuthenticatorException noAuthenticator(String type) {
        return new AuthenticatorException("no authenticator for account type " + type);
    }

    private static void post(Handler handler, Runnable r) {
        (handler != null ? handler : new Handler(Looper.getMainLooper())).post(r);
    }

    /** A future that is already complete, with its callback posted to the handler (or the main thread). */
    private static <V> AccountManagerFuture<V> done(final V value, final AuthenticatorException error,
            final AccountManagerCallback<V> callback, Handler handler) {
        final AccountManagerFuture<V> future = new AccountManagerFuture<V>() {
            public boolean cancel(boolean mayInterruptIfRunning) {
                return false;
            }

            public boolean isCancelled() {
                return false;
            }

            public boolean isDone() {
                return true;
            }

            public V getResult() throws AuthenticatorException {
                if (error != null) throw new AuthenticatorException(error.getMessage());
                return value;
            }

            public V getResult(long timeout, TimeUnit unit) throws AuthenticatorException {
                return getResult();
            }
        };
        if (callback != null) {
            post(handler, new Runnable() {
                public void run() {
                    callback.run(future);
                }
            });
        }
        return future;
    }
}
