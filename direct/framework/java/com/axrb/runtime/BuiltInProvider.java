package com.axrb.runtime;

import android.content.ContentProvider;
import android.content.ContentValues;
import android.net.Uri;

/**
 * A content provider that comes with the runtime rather than the app: what a
 * system package provides on a device. Modules of the runtime name theirs in
 * the property axrb.providers (class names separated by commas).
 */
public abstract class BuiltInProvider extends ContentProvider {
    public abstract String[] authorities();

    @Override
    public boolean onCreate() {
        return true;
    }

    @Override
    public String getType(Uri uri) {
        return null;
    }

    @Override
    public Uri insert(Uri uri, ContentValues values) {
        throw new UnsupportedOperationException("read-only provider");
    }

    @Override
    public int delete(Uri uri, String selection, String[] selectionArgs) {
        throw new UnsupportedOperationException("read-only provider");
    }

    @Override
    public int update(Uri uri, ContentValues values, String selection, String[] selectionArgs) {
        throw new UnsupportedOperationException("read-only provider");
    }
}
