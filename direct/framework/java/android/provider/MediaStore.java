package android.provider;

import android.content.ContentUris;
import android.net.Uri;

/**
 * The addresses of the device's media, which applications watch and query.
 * There is no media provider: queries find nothing, and nothing changes.
 */
public final class MediaStore {
    public static final String AUTHORITY = "media";
    public static final Uri AUTHORITY_URI = Uri.parse("content://" + AUTHORITY);
    public static final String VOLUME_INTERNAL = "internal";
    public static final String VOLUME_EXTERNAL = "external";
    public static final String VOLUME_EXTERNAL_PRIMARY = "external_primary";

    private static Uri uri(String volume, String kind) {
        return Uri.parse("content://" + AUTHORITY + "/" + volume + "/" + kind);
    }

    public static final class Files {
        public static Uri getContentUri(String volumeName) {
            return uri(volumeName, "file");
        }

        public static Uri getContentUri(String volumeName, long rowId) {
            return ContentUris.withAppendedId(getContentUri(volumeName), rowId);
        }
    }

    public static final class Downloads {
        public static final Uri INTERNAL_CONTENT_URI = getContentUri(VOLUME_INTERNAL);
        public static final Uri EXTERNAL_CONTENT_URI = getContentUri(VOLUME_EXTERNAL);

        public static Uri getContentUri(String volumeName) {
            return uri(volumeName, "downloads");
        }

        public static Uri getContentUri(String volumeName, long id) {
            return ContentUris.withAppendedId(getContentUri(volumeName), id);
        }
    }

    public static final class Images {
        public static final class Media {
            public static final Uri INTERNAL_CONTENT_URI = getContentUri(VOLUME_INTERNAL);
            public static final Uri EXTERNAL_CONTENT_URI = getContentUri(VOLUME_EXTERNAL);

            public static Uri getContentUri(String volumeName) {
                return uri(volumeName, "images/media");
            }

            public static Uri getContentUri(String volumeName, long id) {
                return ContentUris.withAppendedId(getContentUri(volumeName), id);
            }
        }

        public static class Thumbnails {
            public static final Uri INTERNAL_CONTENT_URI = getContentUri(VOLUME_INTERNAL);
            public static final Uri EXTERNAL_CONTENT_URI = getContentUri(VOLUME_EXTERNAL);

            public static Uri getContentUri(String volumeName) {
                return uri(volumeName, "images/thumbnails");
            }
        }
    }

    public static final class Video {
        public static final class Media {
            public static final Uri INTERNAL_CONTENT_URI = getContentUri(VOLUME_INTERNAL);
            public static final Uri EXTERNAL_CONTENT_URI = getContentUri(VOLUME_EXTERNAL);

            public static Uri getContentUri(String volumeName) {
                return uri(volumeName, "video/media");
            }

            public static Uri getContentUri(String volumeName, long id) {
                return ContentUris.withAppendedId(getContentUri(volumeName), id);
            }
        }

        public static class Thumbnails {
            public static final Uri INTERNAL_CONTENT_URI = getContentUri(VOLUME_INTERNAL);
            public static final Uri EXTERNAL_CONTENT_URI = getContentUri(VOLUME_EXTERNAL);

            public static Uri getContentUri(String volumeName) {
                return uri(volumeName, "video/thumbnails");
            }
        }
    }

    public static final class Audio {
        public static final class Media {
            public static final Uri INTERNAL_CONTENT_URI = getContentUri(VOLUME_INTERNAL);
            public static final Uri EXTERNAL_CONTENT_URI = getContentUri(VOLUME_EXTERNAL);

            public static Uri getContentUri(String volumeName) {
                return uri(volumeName, "audio/media");
            }

            public static Uri getContentUri(String volumeName, long id) {
                return ContentUris.withAppendedId(getContentUri(volumeName), id);
            }
        }

        public static final class Albums {
            public static final Uri INTERNAL_CONTENT_URI = getContentUri(VOLUME_INTERNAL);
            public static final Uri EXTERNAL_CONTENT_URI = getContentUri(VOLUME_EXTERNAL);

            public static Uri getContentUri(String volumeName) {
                return uri(volumeName, "audio/albums");
            }
        }

        public static final class Artists {
            public static final Uri INTERNAL_CONTENT_URI = getContentUri(VOLUME_INTERNAL);
            public static final Uri EXTERNAL_CONTENT_URI = getContentUri(VOLUME_EXTERNAL);

            public static Uri getContentUri(String volumeName) {
                return uri(volumeName, "audio/artists");
            }
        }

        public static final class Playlists {
            public static final Uri INTERNAL_CONTENT_URI = getContentUri(VOLUME_INTERNAL);
            public static final Uri EXTERNAL_CONTENT_URI = getContentUri(VOLUME_EXTERNAL);

            public static Uri getContentUri(String volumeName) {
                return uri(volumeName, "audio/playlists");
            }
        }

        public static final class Genres {
            public static final Uri INTERNAL_CONTENT_URI = getContentUri(VOLUME_INTERNAL);
            public static final Uri EXTERNAL_CONTENT_URI = getContentUri(VOLUME_EXTERNAL);

            public static Uri getContentUri(String volumeName) {
                return uri(volumeName, "audio/genres");
            }
        }
    }
}
