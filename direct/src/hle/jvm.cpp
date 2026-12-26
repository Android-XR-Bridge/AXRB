// HotSpot in the HLE runtime: creation, guest library loading for Java
// (com.axrb.runtime.NativeLoader) and the app's main thread.

#include "java_sockets.h"
#include "jni_bridge.h"
#include "jni_util.h"
#include "../crash.h"

#include "libc.h"
#include "loader.h"

#include "../code_store.h"
#include "../cpu.h"
#include "../linux_sockets.h"
#include "../log.h"
#include "../platform/host_fs.h"
#include "../platform/os.h"
#include "../vfs.h"

#include <jni.h>

#ifdef __linux__
#include <langinfo.h>
#include <locale.h>
#endif

#include <chrono>
#include <cstring>
#include <cstdlib>
#include <fstream>
#include <limits>
#include <map>
#include <mutex>
#include <thread>

namespace axrb::hle {

namespace {

using CreateJavaVM = jint(JNICALL*)(JavaVM**, void**, void*);

GuestThread& calling_thread() {
    GuestThread* t = current_thread();
    return t ? *t : *libc::adopt_current_thread();
}

// Java_<class>_<method>[__<signature>] -> binary class name, method, signature.
bool decode_jni_name(const std::string& symbol, std::string& cls, std::string& method, std::string& signature) {
    if (symbol.rfind("Java_", 0) != 0) return false;
    // Split at unescaped underscores; "__" starts the signature.
    std::vector<std::string> parts;
    std::string current, sig;
    bool in_signature = false;
    for (size_t i = 5; i < symbol.size(); ++i) {
        const char c = symbol[i];
        if (c != '_') {
            (in_signature ? sig : current) += c;
            continue;
        }
        const char next = i + 1 < symbol.size() ? symbol[i + 1] : 0;
        std::string& out = in_signature ? sig : current;
        if (next == '1') {
            out += '_';
            ++i;
        } else if (next == '2') {
            out += ';';
            ++i;
        } else if (next == '3') {
            out += '[';
            ++i;
        } else if (next == '0' && i + 5 < symbol.size()) {
            const unsigned code = static_cast<unsigned>(std::stoul(symbol.substr(i + 2, 4), nullptr, 16));
            if (code < 0x80) out += static_cast<char>(code);
            else return false;  // non-ASCII names are not used by games
            i += 5;
        } else if (next == '_' && !in_signature) {
            parts.push_back(current);
            current.clear();
            in_signature = true;
            ++i;
        } else if (!in_signature) {
            parts.push_back(current);
            current.clear();
        } else {
            sig += '/';
        }
    }
    if (!in_signature) parts.push_back(current);
    if (parts.size() < 2) return false;
    method = parts.back();
    parts.pop_back();
    cls.clear();
    for (size_t i = 0; i < parts.size(); ++i) cls += (i ? "." : "") + parts[i];
    if (in_signature) signature = "(" + sig + ")";
    else signature.clear();
    return true;
}

// One System.load or loadLibrary at a time, each with its JNI_OnLoad, as Runtime's
// synchronized methods have it on Android. The loader's own lock is free while
// JNI_OnLoad runs: it may start threads, which need that lock, and wait for them.
std::recursive_mutex g_load_lock;

jstring JNICALL native_load(JNIEnv* env, jclass, jstring name_text, jobject loader) {
    const std::string name = utf8(env, name_text);
    GuestThread& t = calling_thread();
    std::string error;
    std::lock_guard<std::recursive_mutex> held(g_load_lock);
    Library* library = load_library(t, name, kRtldNow, error);
    if (!library) return env->NewStringUTF(error.c_str());
    error = bind_library(t, library, loader);
    return error.empty() ? nullptr : env->NewStringUTF(error.c_str());
}

jstring JNICALL native_find_library(JNIEnv* env, jclass, jstring name) {
    const std::string n = utf8(env, name);
    std::string error;
    Library* library = load_library(calling_thread(), n, kRtldNoLoad, error);
    return library ? env->NewStringUTF(n.c_str()) : nullptr;
}

enum class OnLoad { Running, Good, Failed };
std::map<Library*, OnLoad> g_bound;  // the libraries Java has loaded, under g_load_lock

jboolean JNICALL native_guest_file_exists(JNIEnv* env, jclass, jstring path) {
    Resolved out;
    if (vfs().resolve(Vfs::normalize("/", utf8(env, path)), true, out) < 0 || out.kind == Resolved::None) return JNI_FALSE;
    if (out.kind != Resolved::Host) return JNI_TRUE;
    bool directory = false;
    return os::path_exists(out.host, &directory) && !directory ? JNI_TRUE : JNI_FALSE;
}

// Where this session's JVM comes from, for converting code at run time.
std::wstring g_java;       // the java program
std::wstring g_framework;  // the directory of framework.jar and the converter
std::wstring g_converted;  // the directory for the results, kept between sessions
std::wstring g_app_jar;    // the app's own code, which that code uses

// What stands between the entries of a class path.
#ifdef _WIN32
constexpr wchar_t kPathSeparator = L';';
#else
constexpr wchar_t kPathSeparator = L':';
#endif
// A path of the host as another program takes it.
std::wstring host_path(const std::wstring& path) { return os::fs_path(path).wstring(); }

// Converts an APK, jar or DEX file that the app loads classes from, as it was
// done for the app itself before it started. Once per content.
jstring JNICALL native_converted_jar(JNIEnv* env, jclass, jstring path) {
    const std::string name = utf8(env, path);
    Resolved found;
    if (vfs().resolve(Vfs::normalize("/", name), true, found) < 0 || found.kind != Resolved::Host) return nullptr;
    std::ifstream in(os::fs_path(found.host), std::ios::binary);
    if (!in) return nullptr;  // As on Android, a loader over no file only has no classes.
    uint64_t hash = 14695981039346656037ull;  // FNV-1a
    std::vector<char> part(1 << 16);
    while (in.read(part.data(), static_cast<std::streamsize>(part.size())), in.gcount() > 0)
        for (std::streamsize i = 0; i < in.gcount(); ++i) hash = (hash ^ static_cast<uint8_t>(part[static_cast<size_t>(i)])) * 1099511628211ull;
    in.close();

    static std::mutex lock;
    std::lock_guard<std::mutex> held(lock);
    char file[24];
    std::snprintf(file, sizeof file, "%016llx.jar", static_cast<unsigned long long>(hash));
    const std::wstring jar = g_converted + L"\\" + widen(file);
    if (!os::path_exists(jar)) {
        LOGI("jvm", "converting %s, which the app loads code from", name.c_str());
        os::make_directory(g_converted);
        // It ends before code from the slower compiler (C2) would pay off.
        std::vector<std::wstring> arguments = {L"-Xmx2g", L"-XX:TieredStopAtLevel=1", L"-cp",
                                                     host_path(g_framework + L"\\axrb-converter.jar") + kPathSeparator + host_path(g_framework + L"\\lib\\*"),
                                                     L"com.axrb.converter.Main", host_path(found.host), host_path(jar)};
        if (!g_app_jar.empty()) arguments.push_back(host_path(g_app_jar));
        std::string error;
        const int code = os::run_program(g_java, arguments, &error);
        if (code == -1 && !error.empty()) {
            LOGE("jvm", "cannot start the converter (%s)", error.c_str());
            return nullptr;
        }
        if (code != 0) {
            LOGE("jvm", "%s could not be converted (%d)", name.c_str(), code);
            return nullptr;
        }
    }
    return java_path(env, jar);
}

void JNICALL set_app_class_loader(JNIEnv*, jclass, jobject loader) { jni::set_app_class_loader(loader); }

#ifndef _WIN32
// Whether a path is the host's own (vfs.h): those begin with a slash as well there.
jboolean JNICALL native_is_host_path(JNIEnv* env, jclass, jstring path) { return Vfs::is_host_path(utf8(env, path)) ? JNI_TRUE : JNI_FALSE; }
#endif

jstring JNICALL native_canonical_path(JNIEnv* env, jclass, jstring path) {
    Resolved out;
    if (Vfs::is_host_path(utf8(env, path))) return path;
    if (vfs().resolve(Vfs::normalize("/", utf8(env, path)), true, out) < 0 || out.guest.empty()) return path;
    return env->NewStringUTF(out.guest.c_str());
}

// What the runtime makes up when it is read (/proc/self/status, /sys/...) lies
// in a file of the host for Java: one per name, written anew each time Java asks
// for the path. It must not outlive the session: Windows deletes it with the last
// handle, which this process keeps until it ends in whatever way. Hosts without
// that leave it to the next session.
std::wstring snapshot_prefix() { return os::temporary_directory() + L"axrb-" + std::to_wstring(os::process_id()) + L"_"; }

// Deletes the snapshots of sessions that have ended: "axrb-<process>_proc_..."
// and "..._sys_...", which nothing else is called.
void remove_old_snapshots(const std::wstring& directory) {
    std::vector<std::wstring> old;
    os::list_directory(directory, [&](const std::wstring& name, bool is_directory) {
        constexpr std::wstring_view kStart = L"axrb-";
        if (is_directory || name.compare(0, kStart.size(), kStart) != 0) return;
        size_t at = kStart.size();
        uint64_t process = 0;
        for (; at < name.size() && at < kStart.size() + 10 && name[at] >= L'0' && name[at] <= L'9'; ++at) process = process * 10 + (name[at] - L'0');
        if (at == kStart.size() || process > UINT32_MAX) return;
        if (name.compare(at, 6, L"_proc_") != 0 && name.compare(at, 5, L"_sys_") != 0) return;
        // Their names have no dot: the runtime makes up no file that has one.
        if (name.find(L'.', at) != std::wstring::npos) return;
        if (!os::process_running(static_cast<uint32_t>(process))) old.push_back(directory + name);
    });
    for (const std::wstring& file : old) os::remove_file(file);
}

bool write_snapshot(const std::string& guest, const std::string& content, std::wstring& host) {
    static std::mutex lock;
    static std::map<std::string, os::File>* files = new std::map<std::string, os::File>();  // open until the process has ended
    std::wstring name = widen(guest.substr(1));
    for (wchar_t& c : name)
        if (c == L'/') c = L'_';
    host = snapshot_prefix() + name;
    std::lock_guard<std::mutex> held(lock);
    auto it = files->find(guest);
    if (it == files->end()) {
        if (files->empty()) std::thread(remove_old_snapshots, os::temporary_directory()).detach();
        os::File file = os::kNoFile;
        if (os::file_until_exit(host, file) != 0) return false;
        it = files->emplace(guest, file).first;
    }
    // Never empty meanwhile: another thread may read the last snapshot.
    if (os::file_write(it->second, content.data(), content.size(), 0) != static_cast<int64_t>(content.size())) return false;
    return os::file_resize(it->second, content.size()) == 0;
}

#ifdef _WIN32
// java.io's streams do not share a file for deletion, which the open handle
// asks for: they get this handle (java.io.AxrbSnapshots).
jlong JNICALL native_open_snapshot(JNIEnv* env, jclass, jstring path) {
    const HANDLE file = CreateFileW(widen(utf8(env, path)).c_str(), GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                                    nullptr, OPEN_EXISTING, 0, nullptr);
    return file == INVALID_HANDLE_VALUE ? 0 : static_cast<jlong>(reinterpret_cast<intptr_t>(file));
}
#endif

jstring JNICALL native_host_path(JNIEnv* env, jclass, jstring path) {
    Resolved out;
    if (Vfs::is_host_path(utf8(env, path))) return path;
    if (vfs().resolve(Vfs::normalize("/", utf8(env, path)), true, out) < 0) return nullptr;
    if (out.kind == Resolved::Synthetic && out.reader) {
        if (!write_snapshot(out.guest, out.reader(), out.host)) return nullptr;
    } else if (out.kind != Resolved::Host) {
        return nullptr;
    }
    return java_path(env, out.host);
}

// One fact about a guest path's file for java.io.File (AxrbPaths.query): what
// the JDK would find out from the host path, without the way over it.
jlong JNICALL native_query(JNIEnv* env, jclass, jstring path, jint what) {
    constexpr jlong kUnanswered = std::numeric_limits<jlong>::min();
    enum { kAttributes, kLength, kModified };
    enum { kExists = 1, kRegular = 2, kDirectory = 4 };  // java.io.FileSystem.BA_...
    Resolved out;
    if (!vfs().quick() || vfs().resolve(utf8(env, path), true, out) < 0 || out.kind != Resolved::Host) return kUnanswered;
    os::FileInfo info;
    bool certain = false;
    const int64_t error = os::quick_path_info(out.host, info, &certain);
    if (!certain || (info.directory && what == kLength)) return kUnanswered;
    if (error) return 0;
    switch (what) {
        case kAttributes: return kExists | (info.directory ? kDirectory : kRegular);
        case kLength: return static_cast<jlong>(info.size);
        case kModified: return std::chrono::floor<std::chrono::milliseconds>(std::chrono::nanoseconds(info.modified_ns)).count();
        default: return kUnanswered;
    }
}

}  // namespace

std::string bind_library(GuestThread& thread, Library* library, void* loader_object) {
    // What counts as a failure and the texts are those of LoadNativeLibrary in ART's
    // java_vm_ext.cc. AXRB_DIRECT_ONLOAD_CHECK=0: only a negative version, only once.
    static const bool check = [] {
        const char* setting = std::getenv("AXRB_DIRECT_ONLOAD_CHECK");
        return !setting || std::strcmp(setting, "0") != 0;
    }();
    const uint64_t text = library_path_string(library);  // 0 for the runtime's own
    const std::string path = text ? reinterpret_cast<const char*>(text) : "";
    const auto [entry, first] = g_bound.try_emplace(library, OnLoad::Running);
    OnLoad& state = entry->second;
    if (!first) {  // Running: this thread's JNI_OnLoad loads its own library, which is fine
        if (state != OnLoad::Failed) return {};
        LOGW("jni", "%s: loaded again after its JNI_OnLoad failed (AXRB_DIRECT_ONLOAD_CHECK=0 allows that)", path.c_str());
        return "JNI_OnLoad failed on a previous attempt to load \"" + path + "\"";
    }
    JNIEnv* env = jni::host_env();
    auto loader = static_cast<jobject>(loader_object);
    jclass loader_class = env->FindClass("java/lang/ClassLoader");
    jmethodID load_class = env->GetMethodID(loader_class, "loadClass", "(Ljava/lang/String;)Ljava/lang/Class;");
    jclass reflection = env->FindClass("com/axrb/runtime/Reflection");
    jmethodID natives = env->GetStaticMethodID(reflection, "nativeMethods", "(Ljava/lang/Class;)Ljava/util/Map;");
    jmethodID named = env->GetStaticMethodID(reflection, "nativeDescriptors", "(Ljava/util/Map;Ljava/lang/String;)[Ljava/lang/String;");
    // Global references: a class and its native methods by name, listed once.
    std::map<std::string, std::pair<jclass, jobject>> classes;
    int bound = 0;
    for_each_export(library, [&](const char* symbol, uint64_t address) {
        std::string cls, method, signature;
        if (!decode_jni_name(symbol, cls, method, signature)) return;
        auto it = classes.find(cls);
        if (it == classes.end()) {
            jstring name = env->NewStringUTF(cls.c_str());
            auto c = static_cast<jclass>(env->CallObjectMethod(loader, load_class, name));
            env->DeleteLocalRef(name);
            if (env->ExceptionCheck()) {
                env->ExceptionClear();
                c = nullptr;
            }
            jobject methods = c ? env->CallStaticObjectMethod(reflection, natives, c) : nullptr;
            if (env->ExceptionCheck()) {
                env->ExceptionClear();
                methods = nullptr;
            }
            it = classes.emplace(cls, std::pair{static_cast<jclass>(env->NewGlobalRef(c)), env->NewGlobalRef(methods)}).first;
        }
        const auto [found, methods] = it->second;
        if (!methods) return;
        // The declared native methods of that name; a long-form symbol
        // (with "__<parameters>") picks one overload.
        std::vector<std::string> descriptors;
        jstring name = env->NewStringUTF(method.c_str());
        auto list = static_cast<jobjectArray>(env->CallStaticObjectMethod(reflection, named, methods, name));
        env->DeleteLocalRef(name);
        if (env->ExceptionCheck()) env->ExceptionClear();
        for (jsize i = 0; list && i < env->GetArrayLength(list); ++i) {
            auto d = static_cast<jstring>(env->GetObjectArrayElement(list, i));
            const std::string text = utf8(env, d);
            env->DeleteLocalRef(d);
            if (signature.empty() || text.rfind(signature, 0) == 0) descriptors.push_back(text);
        }
        for (const std::string& d : descriptors) {
            JNINativeMethod m{const_cast<char*>(method.c_str()), const_cast<char*>(d.c_str()), jni::native_stub(address, d.c_str(), false)};
            TRACE("jni", "RegisterNatives %s.%s%s -> %s", cls.c_str(), method.c_str(), d.c_str(), describe_guest_address(address).c_str());
            if (env->RegisterNatives(found, &m, 1) == JNI_OK) ++bound;
            else if (env->ExceptionCheck()) env->ExceptionClear();
        }
    });
    for (auto& [name, c] : classes) {
        env->DeleteGlobalRef(c.first);
        env->DeleteGlobalRef(c.second);
    }
    LOGI("jni", "%d native method(s) bound by name", bound);
    // JNI_OnLoad(JavaVM*, void* reserved)
    if (const uint64_t on_load = find_symbol(library, "JNI_OnLoad")) {
        const int version = static_cast<int>(call_guest(thread, on_load, {jni::guest_vm(), 0}));
        const bool known = version == JNI_VERSION_1_2 || version == JNI_VERSION_1_4 || version == JNI_VERSION_1_6;
        const bool failed = check ? !known : version < 0;
        if (env->ExceptionCheck()) {
            // Android throws it from System.loadLibrary if the version is good. Here it
            // mostly means that the framework lacks something, so the app goes on.
            if (!failed) LOGW("jni", "%s: JNI_OnLoad left an exception, which is ignored:", path.c_str());
            env->ExceptionDescribe();
            env->ExceptionClear();
        }
        if (failed) {
            if (check) state = OnLoad::Failed;
            LOGW("jni", "%s: JNI_OnLoad failed, it returned %d%s", path.c_str(), version, version < 0 ? "" : " (AXRB_DIRECT_ONLOAD_CHECK=0 allows that)");
            return version == JNI_ERR ? "JNI_ERR returned from JNI_OnLoad in \"" + path + "\""
                                      : "Bad JNI version returned from JNI_OnLoad in \"" + path + "\": " + std::to_string(version);
        }
    }
    state = OnLoad::Good;
    return {};
}

static std::wstring parent_directory(const std::wstring& path) {
    const size_t slash = path.find_last_of(L"\\/");
    return slash == std::wstring::npos ? L"." : path.substr(0, slash);
}

bool start_jvm(const JvmOptions& o) {
#ifdef _WIN32
    const std::wstring bin = o.jdk + L"\\bin", library = bin + L"\\server\\jvm.dll";
    g_java = bin + L"\\java.exe";
    SetDllDirectoryW(bin.c_str());
#else
    // A JDK of macOS is a bundle around the directory the others are.
    const std::wstring home = os::path_exists(o.jdk + L"/Contents/Home/bin/java") ? o.jdk + L"/Contents/Home" : o.jdk;
    const std::wstring library = home + L"/lib/server/" + os::library_file_name(L"jvm");
    g_java = home + L"/bin/java";
    // Java names these; none of them is a directory of Android's.
    for (const std::wstring& root : {home, o.app_jar, o.app_jar + L".loaded", os::temporary_directory()}) Vfs::add_host_root(root);
    for (const std::wstring& entry : o.classpath) Vfs::add_host_root(parent_directory(entry));
#endif
    if (!o.classpath.empty()) g_framework = parent_directory(o.classpath[0]);
    g_converted = o.app_jar + L".loaded";
    g_app_jar = o.app_jar;
    std::string error;
    void* jvm = os::library_open(library, &error);
    if (!jvm) {
        LOGE("jvm", "cannot load %s (%s)", narrow(library).c_str(), error.c_str());
        return false;
    }
    auto create = reinterpret_cast<CreateJavaVM>(os::library_symbol(jvm, "JNI_CreateJavaVM"));
    if (!create) return false;
    std::string classpath;
    for (const std::wstring& entry : o.classpath) classpath += (classpath.empty() ? "" : narrow(std::wstring(1, kPathSeparator))) + narrow(host_path(entry));
    std::vector<std::string> texts = {
        "-Djava.class.path=" + classpath,
        "-Daxrb.appJar=" + narrow(host_path(o.app_jar)),
        "-Dfile.encoding=UTF-8",
        "-Djava.awt.headless=true",
        // java.nio names files the guest's way too (com.axrb.runtime.GuestFileSystemProvider).
        "-Djava.nio.file.spi.DefaultFileSystemProvider=com.axrb.runtime.GuestFileSystemProvider",
        "-Xrs",                         // leave signals and console events to the host
        "-XX:-UsePerfData",
        "-XX:+UseG1GC",
        // As on a PC with 4 GB. Otherwise it is a 64th of the PC's memory, which
        // an app fills with garbage before the first collection; above 32 GB
        // that is more than an app's memory class (framework_natives.cpp).
        "-Xms64m",
        "-Xss2m",
        // Converted DEX code is verified on Android at install; HotSpot's
        // verifier rejects some valid dex2jar output.
        "-XX:+UnlockDiagnosticVMOptions",
        "-XX:-BytecodeVerificationRemote",
        // HotSpot leaves methods over 8,000 bytes to its interpreter for good, and
        // conversion makes some methods longer than javac does.
        "-XX:-DontCompileHugeMethods",
        "--add-opens=java.base/java.io=ALL-UNNAMED",
        "--add-opens=java.base/java.lang=ALL-UNNAMED",
        "--add-opens=java.base/java.lang.reflect=ALL-UNNAMED",
        "--add-opens=java.base/java.nio=ALL-UNNAMED",
        "--add-opens=java.base/java.net=ALL-UNNAMED",
        "--enable-native-access=ALL-UNNAMED",
        "-Xlog:jni+resolve=off",
    };
#ifdef _WIN32
    // A Selector wakes itself through a socket named in a temporary directory,
    // which the JDK makes in its own default file system only. No directory has
    // this name, so it takes a connection to itself, as it does without such sockets.
    texts.push_back("-Djdk.net.unixdomain.tmpdir=?");
#endif
#ifdef __linux__
    // Java names files in the encoding of the locale.
    setlocale(LC_CTYPE, "");
    if (std::strcmp(nl_langinfo(CODESET), "UTF-8") != 0) os::set_environment("LC_ALL", "C.UTF-8");
#endif
    if (!o.java_base_patch.empty()) texts.push_back("--patch-module=java.base=" + narrow(host_path(o.java_base_patch)));
    for (const std::string& extra : o.options) texts.push_back(extra);
    std::vector<JavaVMOption> options(texts.size());
    for (size_t i = 0; i < texts.size(); ++i) options[i].optionString = texts[i].data();
    // For the store of translated code: System.exit(0), and Process.killProcess(myPid()),
    // with which many apps end.
    const auto java_exits = +[](jint code) {
        if (code == 0 || code == 9) code_store_ended();
        if (code == 10) crashing();  // ActivityThread: an exception nobody caught
    };
    if (code_store_started()) options.push_back({const_cast<char*>("exit"), reinterpret_cast<void*>(java_exits)});
    JavaVMInitArgs args{};
    args.version = JNI_VERSION_21;
    args.nOptions = static_cast<jint>(options.size());
    args.options = options.data();
    args.ignoreUnrecognized = JNI_FALSE;
    JavaVM* vm = nullptr;
    JNIEnv* env = nullptr;
    const jint r = create(&vm, reinterpret_cast<void**>(&env), &args);
    if (r != JNI_OK) {
        LOGE("jvm", "JNI_CreateJavaVM failed (%d)", r);
        return false;
    }
    reinstall_crash_filter();
    jni::install(vm);
    jclass loader = env->FindClass("com/axrb/runtime/NativeLoader");
    if (!loader) {
        env->ExceptionDescribe();
        LOGE("jvm", "framework.jar is not on the class path");
        return false;
    }
    const JNINativeMethod methods[] = {
        {const_cast<char*>("nativeLoad"), const_cast<char*>("(Ljava/lang/String;Ljava/lang/ClassLoader;)Ljava/lang/String;"), (void*)&native_load},
        {const_cast<char*>("nativeFindLibrary"), const_cast<char*>("(Ljava/lang/String;)Ljava/lang/String;"), (void*)&native_find_library},
        {const_cast<char*>("nativeGuestFileExists"), const_cast<char*>("(Ljava/lang/String;)Z"), (void*)&native_guest_file_exists},
        {const_cast<char*>("nativeConvertedJar"), const_cast<char*>("(Ljava/lang/String;)Ljava/lang/String;"), (void*)&native_converted_jar},
        {const_cast<char*>("nativeSetAppClassLoader"), const_cast<char*>("(Ljava/lang/ClassLoader;)V"), (void*)&set_app_class_loader},
    };
    if (env->RegisterNatives(loader, methods, 5) != JNI_OK) env->ExceptionDescribe();
    // java.io.File's guest paths (java-base-patch.jar).
    if (jclass paths = env->FindClass("java/io/AxrbPaths")) {
        const JNINativeMethod path_methods[] = {
            {const_cast<char*>("hostPath"), const_cast<char*>("(Ljava/lang/String;)Ljava/lang/String;"), (void*)&native_host_path},
            {const_cast<char*>("canonicalPath"), const_cast<char*>("(Ljava/lang/String;)Ljava/lang/String;"), (void*)&native_canonical_path},
            {const_cast<char*>("queryPath"), const_cast<char*>("(Ljava/lang/String;I)J"), (void*)&native_query},
#ifndef _WIN32
            {const_cast<char*>("isHostPath"), const_cast<char*>("(Ljava/lang/String;)Z"), (void*)&native_is_host_path},
#endif
        };
        if (env->RegisterNatives(paths, path_methods, static_cast<jint>(std::size(path_methods))) == JNI_OK)
            env->SetStaticBooleanField(paths, env->GetStaticFieldID(paths, "enabled", "Z"), JNI_TRUE);
        else
            env->ExceptionDescribe();
    } else {
        env->ExceptionClear();
        LOGW("jvm", "java.io has no guest paths (java-base-patch.jar missing)");
    }
#ifdef _WIN32
    if (jclass snapshots = env->FindClass("java/io/AxrbSnapshots")) {
        const JNINativeMethod snapshot_method = {const_cast<char*>("openSnapshot"), const_cast<char*>("(Ljava/lang/String;)J"), (void*)&native_open_snapshot};
        if (env->RegisterNatives(snapshots, &snapshot_method, 1) == JNI_OK)
            env->SetStaticObjectField(snapshots, env->GetStaticFieldID(snapshots, "prefix", "Ljava/lang/String;"), java_path(env, snapshot_prefix()));
    }
    if (env->ExceptionCheck()) env->ExceptionDescribe();
#endif
    // java.io.tmpdir, as Android's ActivityThread sets it. Not as an option:
    // Java then looks for the directory before it knows the guest's paths, and warns.
    if (jclass values = env->FindClass("jdk/internal/util/StaticProperty")) {
        const jstring directory = env->NewStringUTF(o.temporary_directory.c_str());
        if (jfieldID value = env->GetStaticFieldID(values, "JAVA_IO_TMPDIR", "Ljava/lang/String;")) {
            env->SetStaticObjectField(values, value, directory);
            const jclass system = env->FindClass("java/lang/System");
            env->CallStaticObjectMethod(system, env->GetStaticMethodID(system, "setProperty", "(Ljava/lang/String;Ljava/lang/String;)Ljava/lang/String;"),
                                        env->NewStringUTF("java.io.tmpdir"), directory);
        }
    }
    if (env->ExceptionCheck()) env->ExceptionDescribe();
    jclass files = env->FindClass("com/axrb/runtime/GuestFiles");
    const JNINativeMethod file_methods[] = {
        {const_cast<char*>("nativeHostPath"), const_cast<char*>("(Ljava/lang/String;)Ljava/lang/String;"), (void*)&native_host_path}};
    if (!files || env->RegisterNatives(files, file_methods, 1) != JNI_OK) env->ExceptionDescribe();
#ifdef _WIN32
    if (linux_sockets && !register_socket_natives(env)) LOGW("jvm", "Socket.shutdownInput() and shutdownOutput() wake no thread with this JDK");
    if (linux_sockets && !register_selector_natives(env)) LOGW("jvm", "SocketChannel.shutdownInput() and shutdownOutput() wake no Selector with this JDK");
#endif
    if (!register_framework_natives(env)) LOGW("jvm", "some framework natives are missing");
    LOGI("jvm", "HotSpot started (%s)", classpath.c_str());
    return true;
}

int run_activity_thread() {
    JNIEnv* env = jni::host_env();
    const AppEnvironment& app = app_environment();
    jclass thread = env->FindClass("android/app/ActivityThread");
    jmethodID main = thread ? env->GetStaticMethodID(thread, "main", "([Ljava/lang/String;)V") : nullptr;
    if (!main) {
        env->ExceptionDescribe();
        return 1;
    }
    const std::string values[] = {app.package, app.application_class, app.activity, app.label, app.guest_apk, app.data_dir,
                                  std::to_string(app.target_sdk), std::to_string(app.min_sdk)};
    jobjectArray args = env->NewObjectArray(8, env->FindClass("java/lang/String"), nullptr);
    for (jsize i = 0; i < 8; ++i) env->SetObjectArrayElement(args, i, env->NewStringUTF(values[i].c_str()));
    env->CallStaticVoidMethod(thread, main, args);
    if (env->ExceptionCheck()) {
        env->ExceptionDescribe();
        return 1;
    }
    return 0;
}

}  // namespace axrb::hle
