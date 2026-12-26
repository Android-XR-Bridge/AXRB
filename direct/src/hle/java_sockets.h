#pragma once

#include <jni.h>

namespace axrb::hle {
// Makes the JDK's shutdownInput() and shutdownOutput() wake who waits on the
// socket, as on Android. False: this JDK is not like that (they do not).
bool register_socket_natives(JNIEnv* env);
}  // namespace axrb::hle
