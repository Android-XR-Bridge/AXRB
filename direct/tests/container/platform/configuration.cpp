// What the NDK's AConfiguration says, for NativeConfiguration.java.
#include <android/asset_manager_jni.h>
#include <android/configuration.h>
#include <jni.h>

// The language and country as four bytes, then the numbers in the order of NativeConfiguration.fromJava().
extern "C" JNIEXPORT jintArray JNICALL Java_axrb_test_platform_NativeConfiguration_read(JNIEnv* env, jclass, jobject assets) {
    AConfiguration* c = AConfiguration_new();
    AConfiguration_fromAssetManager(c, AAssetManager_fromJava(env, assets));
    char language[2], country[2];
    AConfiguration_getLanguage(c, language);
    AConfiguration_getCountry(c, country);
    const jint values[] = {
        static_cast<unsigned char>(language[0]), static_cast<unsigned char>(language[1]), static_cast<unsigned char>(country[0]),
        static_cast<unsigned char>(country[1]), AConfiguration_getMcc(c), AConfiguration_getMnc(c), AConfiguration_getOrientation(c),
        AConfiguration_getTouchscreen(c), AConfiguration_getDensity(c), AConfiguration_getKeyboard(c), AConfiguration_getNavigation(c),
        AConfiguration_getSmallestScreenWidthDp(c), AConfiguration_getScreenWidthDp(c), AConfiguration_getScreenHeightDp(c),
        AConfiguration_getScreenSize(c), AConfiguration_getScreenLong(c), AConfiguration_getLayoutDirection(c), AConfiguration_getUiModeType(c),
        AConfiguration_getUiModeNight(c), AConfiguration_getSdkVersion(c)};
    AConfiguration_delete(c);
    const jsize n = sizeof(values) / sizeof(values[0]);
    jintArray out = env->NewIntArray(n);
    env->SetIntArrayRegion(out, 0, n, values);
    return out;
}

// Whether a configuration with these codes is for the app's language and country.
extern "C" JNIEXPORT jboolean JNICALL Java_axrb_test_platform_NativeConfiguration_matches(JNIEnv* env, jclass, jobject assets, jstring language,
                                                                                         jstring country) {
    AConfiguration *app = AConfiguration_new(), *own = AConfiguration_new();
    AConfiguration_fromAssetManager(app, AAssetManager_fromJava(env, assets));
    AConfiguration_copy(own, app);
    const char *l = env->GetStringUTFChars(language, nullptr), *c = env->GetStringUTFChars(country, nullptr);
    AConfiguration_setLanguage(own, l);
    AConfiguration_setCountry(own, c);
    env->ReleaseStringUTFChars(language, l);
    env->ReleaseStringUTFChars(country, c);
    const bool same = AConfiguration_match(own, app) && !(AConfiguration_diff(own, app) & ACONFIGURATION_LOCALE);
    AConfiguration_delete(own);
    AConfiguration_delete(app);
    return same;
}
