package com.axrb.xr;

import android.database.Cursor;
import android.database.MatrixCursor;
import android.net.Uri;
import com.axrb.runtime.BuiltInProvider;
import java.util.List;

/**
 * The OpenXR runtime broker (org.khronos.openxr.[system_]runtime_broker) as a
 * built-in provider: it names AXRB's runtime, which the runner installs in the
 * guest (system property axrb.openxr.runtime = its .so path).
 */
public final class OpenXrRuntimeBroker extends BuiltInProvider {
    static final String SYSTEM_AUTHORITY = "org.khronos.openxr.system_runtime_broker";
    static final String INSTALLABLE_AUTHORITY = "org.khronos.openxr.runtime_broker";
    private static final String PACKAGE = "com.axrb.openxrruntime";

    @Override
    public String[] authorities() {
        return new String[] {SYSTEM_AUTHORITY, INSTALLABLE_AUTHORITY};
    }

    /** openxr/<major>/abi/<abi>/runtimes/active[/<package>/functions] */
    @Override
    public Cursor query(Uri uri, String[] projection, String selection, String[] selectionArgs, String sortOrder) {
        String so = System.getProperty("axrb.openxr.runtime");
        if (so == null) return null;
        List<String> p = uri.getPathSegments();
        if (p.size() < 6 || !"openxr".equals(p.get(0)) || !"abi".equals(p.get(2)) || !"runtimes".equals(p.get(4))
                || !"active".equals(p.get(5))) {
            return null;
        }
        if (!"arm64-v8a".equals(p.get(3))) return new MatrixCursor(new String[] {"package_name"});
        if (p.size() > 6) {
            // functions table: the runtime exports xrNegotiateLoaderRuntimeInterface under its own name
            return new MatrixCursor(new String[] {"function_name", "symbol_name"});
        }
        int slash = so.lastIndexOf('/');
        MatrixCursor c = new MatrixCursor(new String[] {"package_name", "native_lib_dir", "so_filename", "has_functions"});
        c.addRow(new Object[] {PACKAGE, so.substring(0, slash), so.substring(slash + 1), Integer.valueOf(0)});
        return c;
    }
}
