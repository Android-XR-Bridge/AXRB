package android.view;

import android.content.Context;
import android.content.ContextWrapper;
import android.content.res.AssetManager;
import android.content.res.Configuration;
import android.content.res.Resources;

public class ContextThemeWrapper extends ContextWrapper {
    private int mThemeResource;
    private Resources.Theme mTheme;

    public ContextThemeWrapper() {
        super(null);
    }

    public ContextThemeWrapper(Context base, int themeResId) {
        super(base);
        mThemeResource = themeResId;
    }

    @Override
    protected void attachBaseContext(Context newBase) {
        super.attachBaseContext(newBase);
    }

    private Context mConfigured;
    private boolean mAsked;

    /** Lays a configuration over the display's for this context's resources. Only once, and before anything asked for them. */
    public void applyOverrideConfiguration(Configuration overrideConfiguration) {
        if (mAsked) throw new IllegalStateException("getResources() or getAssets() has already been called");
        if (mConfigured != null) throw new IllegalStateException("Override configuration has already been set");
        mConfigured = createConfigurationContext(overrideConfiguration);
    }

    @Override
    public Resources getResources() {
        mAsked = true;
        return mConfigured != null ? mConfigured.getResources() : super.getResources();
    }

    @Override
    public AssetManager getAssets() {
        return getResources().getAssets();
    }

    @Override
    public void setTheme(int resid) {
        if (mThemeResource != resid) {
            mThemeResource = resid;
            mTheme = null;
        }
    }

    /** @hide */
    public int getThemeResId() {
        return mThemeResource;
    }

    public Resources.Theme getTheme() {
        if (mTheme == null) {
            mTheme = getResources().newTheme();
            // On top of what is wrapped: a dialog's theme only overlays its activity's.
            final Context base = getBaseContext();
            if (base != null) mTheme.setTo(base.getTheme());
            if (mThemeResource != 0) mTheme.applyStyle(mThemeResource, true);
        }
        return mTheme;
    }
}
