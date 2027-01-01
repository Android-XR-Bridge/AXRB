package com.android.internal.view;

import android.view.InputQueue;

/** A root view whose window can hand its input to native code (hidden on Android). */
public interface RootViewSurfaceTaker {
    /** Who gets the window's input instead of its views; null for nobody. */
    InputQueue.Callback willYouTakeTheInputQueue();
}
