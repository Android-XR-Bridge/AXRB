package android.system;

import java.io.FileDescriptor;

/** One descriptor of Os.poll(). */
public final class StructPollfd {
    public FileDescriptor fd;
    public short events;
    public short revents;
    public Object userData;

    @Override
    public String toString() {
        return "StructPollfd[fd=" + fd + ",events=" + events + ",revents=" + revents + "]";
    }
}
