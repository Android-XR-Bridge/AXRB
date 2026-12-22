package android.media;

import android.content.Context;
import android.content.res.AssetFileDescriptor;
import android.net.Uri;
import android.os.ParcelFileDescriptor;
import com.axrb.runtime.FileDescriptors;
import com.axrb.runtime.MediaHost;
import java.io.File;
import java.io.FileDescriptor;
import java.io.FileNotFoundException;
import java.io.IOException;

/** Hidden: opens the host's demuxer for what the media classes' setDataSource methods take. */
final class MediaSource {
    private MediaSource() {}

    private static long opened(long extractor, Object what) throws IOException {
        if (extractor == 0) throw new IOException("Failed to instantiate extractor for " + what);
        return extractor;
    }

    static long open(String path) throws IOException {
        if (path == null) throw new IllegalArgumentException("no path");
        final String lower = path.toLowerCase(java.util.Locale.ROOT);
        if (lower.startsWith("http://") || lower.startsWith("https://")) return opened(MediaHost.extractorOpen(path), "a network address");
        final String file = lower.startsWith("file:") ? Uri.parse(path).getPath() : path;
        final ParcelFileDescriptor fd = ParcelFileDescriptor.open(new File(file), ParcelFileDescriptor.MODE_READ_ONLY);
        try {
            return open(fd.getFileDescriptor(), 0, -1);
        } finally {
            fd.close();
        }
    }

    static long open(FileDescriptor fd, long offset, long length) throws IOException {
        final int number = FileDescriptors.get(fd);
        if (number < 0) throw new IllegalArgumentException("invalid file descriptor");
        if (offset < 0) throw new IllegalArgumentException("invalid offset");
        // MediaPlayer's "to the end" is 0x7ffffffffffffff.
        return opened(MediaHost.extractorOpen(number, offset, length == 0x7ffffffffffffffL ? -1 : length), "a file");
    }

    static long open(AssetFileDescriptor afd) throws IOException {
        if (afd == null) throw new IllegalArgumentException("no descriptor");
        return open(afd.getFileDescriptor(), afd.getStartOffset(), afd.getDeclaredLength());
    }

    static long open(MediaDataSource source) throws IOException {
        if (source == null) throw new IllegalArgumentException("no source");
        return opened(MediaHost.extractorOpen(source), "a MediaDataSource");
    }

    static long open(Context context, Uri uri) throws IOException {
        final String scheme = uri.getScheme();
        if (scheme == null || scheme.equals("file")) return open(uri.getPath());
        if (scheme.equals("content") || scheme.equals("android.resource")) {
            final AssetFileDescriptor afd = context.getContentResolver().openAssetFileDescriptor(uri, "r");
            if (afd == null) throw new FileNotFoundException(uri.toString());
            try {
                return open(afd);
            } finally {
                afd.close();
            }
        }
        return open(uri.toString());
    }
}
