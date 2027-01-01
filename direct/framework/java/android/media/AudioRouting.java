package android.media;

import android.os.Handler;

/** Which device sound goes to; the PC's default one. */
public interface AudioRouting {
    interface OnRoutingChangedListener {
        void onRoutingChanged(AudioRouting router);
    }

    boolean setPreferredDevice(AudioDeviceInfo deviceInfo);

    AudioDeviceInfo getPreferredDevice();

    AudioDeviceInfo getRoutedDevice();

    void addOnRoutingChangedListener(OnRoutingChangedListener listener, Handler handler);

    void removeOnRoutingChangedListener(OnRoutingChangedListener listener);
}
