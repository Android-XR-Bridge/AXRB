package android.view;

import android.content.Context;
import android.content.ContextWrapper;
import android.content.res.AssetManager;
import android.content.res.Configuration;
import android.content.res.Resources;

public class ContextThemeWrapper extends ContextWrapper {
    private int mThemeResource;
    private Resources.Theme mTheme;
    private LayoutInflater mInflater;

    public ContextThemeWrapper() {
        super(null);
    }

    public ContextThemeWrapper(Context base, int themeResId) {
        super(base);
        mThemeResource = themeResId;
    }

    /** With exactly this theme, not one on top of what is wrapped. */
    public ContextThemeWrapper(Context base, Resources.Theme theme) {
        super(base);
        mTheme = theme;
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
        if (mThemeResource == resid) return;
        mThemeResource = resid;
        // What an earlier call set stays underneath, for all that the new style does not name.
        if (getBaseContext() != null) applyTheme();
    }

    public void setTheme(Resources.Theme theme) {
        mTheme = theme;
    }

    /** @hide */
    public int getThemeResId() {
        return mThemeResource;
    }

    public Resources.Theme getTheme() {
        if (mTheme == null) applyTheme();
        return mTheme;
    }

    private void applyTheme() {
        final boolean first = mTheme == null;
        if (first) {
            mTheme = getResources().newTheme();
            // On top of what is wrapped: a dialog's theme only overlays its activity's.
            final Context base = getBaseContext();
            if (base != null) mTheme.setTo(base.getTheme());
        }
        if (mThemeResource != 0) onApplyThemeResource(mTheme, mThemeResource, first);
    }

    /** Puts a style on the theme; first tells whether the theme is a new one. */
    protected void onApplyThemeResource(Resources.Theme theme, int resid, boolean first) {
        theme.applyStyle(resid, true);
    }

    /** The LayoutInflater is one of this context, so that the views it makes have this theme. */
    @Override
    public Object getSystemService(String name) {
        if (!LAYOUT_INFLATER_SERVICE.equals(name)) return super.getSystemService(name);
        if (mInflater == null) mInflater = LayoutInflater.from(getBaseContext()).cloneInContext(this);
        return mInflater;
    }
}
