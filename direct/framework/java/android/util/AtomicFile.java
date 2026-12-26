package android.util;

import java.io.File;
import java.io.FileInputStream;
import java.io.FileNotFoundException;
import java.io.FileOutputStream;
import java.io.IOException;

/**
 * A file whose content is always the old one or the new one, whatever ends
 * the app in the middle of writing: the new content goes to NAME.new, which
 * takes the place of the file once it is complete. NAME.bak is what earlier
 * versions of Android kept the old content in while they wrote.
 */
public class AtomicFile {
    private final File mFile;
    private final File mNew;
    private final File mBackup;

    public AtomicFile(File baseName) {
        mFile = baseName;
        mNew = new File(baseName.getPath() + ".new");
        mBackup = new File(baseName.getPath() + ".bak");
    }

    public File getBaseFile() {
        return mFile;
    }

    public void delete() {
        mFile.delete();
        mNew.delete();
        mBackup.delete();
    }

    /** To be ended with finishWrite() or failWrite(), not with close(). */
    public FileOutputStream startWrite() throws IOException {
        restoreBackup();
        final File directory = mNew.getParentFile();
        if (directory != null && !directory.isDirectory()) directory.mkdirs();
        try {
            return new FileOutputStream(mNew);
        } catch (FileNotFoundException e) {
            throw new IOException("Failed to create new file " + mNew, e);
        }
    }

    public void finishWrite(FileOutputStream str) {
        if (str == null) return;
        close(str);
        replace(mNew);
    }

    public void failWrite(FileOutputStream str) {
        if (str == null) return;
        close(str);
        if (!mNew.delete()) Log.e("AtomicFile", "Failed to delete new file " + mNew);
    }

    public FileInputStream openRead() throws FileNotFoundException {
        restoreBackup();
        // What a write that never came to its end has left.
        if (mFile.exists() && mNew.exists()) mNew.delete();
        return new FileInputStream(mFile);
    }

    public byte[] readFully() throws IOException {
        try (FileInputStream in = openRead()) {
            return in.readAllBytes();
        }
    }

    public long getLastModifiedTime() {
        return (mBackup.exists() ? mBackup : mFile).lastModified();
    }

    @Override
    public String toString() {
        return "AtomicFile[" + mFile + "]";
    }

    private void restoreBackup() {
        if (mBackup.exists()) replace(mBackup);
    }

    private void replace(File source) {
        if (mFile.isDirectory()) mFile.delete();  // only if it is empty
        if (!source.renameTo(mFile)) Log.e("AtomicFile", "Failed to rename " + source + " to " + mFile);
    }

    private static void close(FileOutputStream out) {
        try {
            out.getFD().sync();
        } catch (IOException e) {
            Log.e("AtomicFile", "Failed to sync file output stream", e);
        }
        try {
            out.close();
        } catch (IOException e) {
            Log.e("AtomicFile", "Failed to close file output stream", e);
        }
    }
}
