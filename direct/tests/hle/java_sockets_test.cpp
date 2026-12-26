// Puts the runtime's socket natives (src/hle/java_sockets.h) into the JDK that
// loads this library: JavaSocketsTest.java, JavaSelectorTest.java.

#include "hle/java_sockets.h"

extern "C" JNIEXPORT jint JNICALL JNI_OnLoad(JavaVM* vm, void*) {
    JNIEnv* env = nullptr;
    if (vm->GetEnv(reinterpret_cast<void**>(&env), JNI_VERSION_21) != JNI_OK || !axrb::hle::register_socket_natives(env) ||
        !axrb::hle::register_selector_natives(env))
        return JNI_ERR;
    return JNI_VERSION_21;
}
