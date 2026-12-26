#pragma once

#include <jni.h>

namespace axrb::hle {
// Makes the JDK's shutdownInput() and shutdownOutput() wake who waits on the
// socket, as on Android. False: this JDK is not like that (they do not).
bool register_socket_natives(JNIEnv* env);
// The same for a Selector that watches the channel (java_selectors_windows.cpp).
bool register_selector_natives(JNIEnv* env);
// The input or output of `socket` was shut down here.
void tell_selectors(JNIEnv* env, jlong socket, bool input, bool output);
}  // namespace axrb::hle
