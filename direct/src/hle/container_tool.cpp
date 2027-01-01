// axrb-container: installs Android apps on this PC and runs them, each in a
// container of its own (container_store.h). The apps run in axrb-direct.exe
// (axrb-hle on macOS and Linux);
// this program makes its command line, keeps two sessions from sharing one
// container and ends a session when asked to.
//
// A container separates the apps' files and settings. It is no security
// boundary: an app's code runs with the rights of the user who started it.

#include "container_host.h"
#include "container_store.h"

#ifdef _WIN32
#include <windows.h>
#endif

#include "arun/zip_reader.h"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <optional>
#include <string>
#include <thread>
#include <vector>

namespace fs = std::filesystem;
using namespace axrb::hle;
using host::narrow;
using host::widen;

namespace {

constexpr int kFailed = 1, kUsage = 2;

std::string show(const fs::path& path) { return narrow(path.wstring()); }

int fail(const std::string& message) {
    std::fprintf(stderr, "axrb-container: %s\n", message.c_str());
    return kFailed;
}

// Every setting with its values, in lines of the help's width.
std::string settings_help() {
    std::string out = "SETTINGS:";
    size_t begin = 0;
    for (const LaunchSetting& s : launch_settings()) {
        std::string values = s.values;
        if (&s != launch_settings().data()) out += ",";
        // The sound device by the name it has on this system.
        if (const size_t at = values.find("device"); at != std::string::npos) values.replace(at, 6, host::kAudioDevice);
        if (out.size() - begin + std::string(s.option).size() + values.size() > 110) {
            out += "\n ";
            begin = out.size() - 1;
        }
        out += std::string(" ") + s.option + " " + values;
    }
    return out;
}

int usage() {
    std::fprintf(stderr,
        "usage: axrb-container [--root DIR] COMMAND\n"
        "  install APK [--name NAME] [--obb DIR | --move-obb DIR] [SETTINGS]\n"
        "                                                     installs or updates an app; its data stays.\n"
        "                                                     --obb copies the expansion files in DIR, --move-obb takes\n"
        "                                                     DIR itself: at once, and uninstall deletes it\n"
        "  list [--json]\n"
        "  info NAME|APK [--json]                             what an app is and how it would run\n"
        "  set NAME SETTINGS                                  changes how it runs; \"\" goes back to automatic\n"
        "  run NAME [SETTINGS] [--detach] [--jdk DIR] [-- OPTIONS]\n"
        "                                                     OPTIONS go to the runtime as they are\n"
        "  stop NAME                                          asks the app to end, as closing its window does\n"
        "  clear NAME                                         deletes what the app saved\n"
        "  uninstall NAME                                     deletes the app and what it saved\n"
        "NAME is the container's, the app's package unless --name gave another.\n"
        "%s\n"
        "Containers are in --root, AXRB_CONTAINERS or %s.\n",
        settings_help().c_str(), host::kDefaultRoot);
    return kUsage;
}

// --- the runtime's files ---------------------------------------------------------------------

struct Runtime {
    fs::path program, framework, companion;
};

// Beside this program, or one directory up as the build has them.
bool find_runtime(Runtime& r) {
    const fs::path here = host::program_file().parent_path();
    std::error_code ec;
    r.program = here / host::kRuntimeProgram;
    for (const fs::path& base : {here, here.parent_path()}) {
        if (r.framework.empty() && fs::exists(base / "framework" / "framework.jar", ec)) r.framework = base / "framework";
        const fs::path so = base / "guest" / "lib64" / "libaxrb_libc.so";
        if (r.companion.empty() && fs::exists(so, ec)) r.companion = so;
    }
    if (!fs::exists(r.program, ec)) return fail(std::string(host::kRuntimeProgram) + " is not beside this program"), false;
    if (r.framework.empty()) return fail("no " + show(fs::path("framework") / "framework.jar") + " beside this program or above it"), false;
    if (r.companion.empty()) return fail("no " + show(fs::path("guest") / "lib64" / "libaxrb_libc.so") + " beside this program or above it"), false;
    return true;
}

std::optional<fs::path> find_jdk(const std::wstring& asked) {
    if (!asked.empty()) {
        if (host::usable_jdk(asked)) return asked;
        fail("no JDK in " + narrow(asked));
        return std::nullopt;
    }
    for (const wchar_t* name : {L"AXRB_JDK", L"JAVA_HOME"})
        if (const fs::path p = host::environment(name); host::usable_jdk(p)) return p;
    if (const std::vector<fs::path> found = host::installed_jdks(); !found.empty()) return found.back();
    fail("no JDK 21 found; name one with --jdk or AXRB_JDK");
    return std::nullopt;
}

// Another converter makes other code from the same APK, and so does this switch (LockedMethods.java).
std::string converter_version(const Runtime& r) {
    std::error_code ec;
    const fs::path jar = r.framework / "axrb-converter.jar";
    const auto size = fs::file_size(jar, ec);
    const auto time = static_cast<int64_t>(fs::last_write_time(jar, ec).time_since_epoch().count());  // 128 bits in libc++
    const char* const locks = host::environment(L"AXRB_DIRECT_DEX_LOCKS") == L"0" ? "-locks=0" : "";
    return ec ? std::string() : std::to_string(size) + "-" + std::to_string(time) + locks;
}

// --- sessions -------------------------------------------------------------------------------------

using Held = std::unique_ptr<host::Lock>;
Held hold(const ContainerStore& store, const std::string& name) { return host::lock_container(store.directory(name)); }
bool running(const ContainerStore& store, const std::string& name) { return host::container_in_use(store.directory(name)); }
int in_use(const std::string& name) { return fail(name + " is running; stop it first"); }

// --- commands ------------------------------------------------------------------------------------------

struct Arguments {
    std::vector<std::string> words;     // the command and what it is about
    LaunchSettings settings;
    std::vector<std::string> cleared;   // options given as ""
    std::wstring root, obb, move_obb, jdk;
    std::string name;
    bool json = false, detach = false;
    std::vector<std::wstring> passed;   // after "--"
};

std::string* setting(LaunchSettings& s, const std::string& option) {
    for (const LaunchSetting& known : launch_settings())
        if (option == known.option) return &(s.*known.text);
    return nullptr;
}

bool parse(const std::vector<std::wstring>& given, Arguments& a) {
    for (size_t i = 0; i < given.size(); ++i) {
        const std::string word = narrow(given[i]);
        if (word == "--") {
            a.passed.assign(given.begin() + i + 1, given.end());
            return true;
        }
        if (word == "--json") a.json = true;
        else if (word == "--detach") a.detach = true;
        else if (!word.starts_with("--")) a.words.push_back(word);
        else {
            if (i + 1 >= given.size()) return fail(word + " needs a value"), false;
            const std::wstring value = given[++i];
            if (word == "--root") a.root = value;
            else if (word == "--obb") a.obb = value;
            else if (word == "--move-obb") a.move_obb = value;
            else if (word == "--jdk") a.jdk = value;
            else if (word == "--name") a.name = narrow(value);
            else if (std::string* s = setting(a.settings, word)) {
                *s = narrow(value);
                if (value.empty()) a.cleared.push_back(word);
            } else {
                return fail("unknown option " + word), false;
            }
        }
    }
    return true;
}

// Settings the runtime takes for this app.
bool checked_plan(const LaunchSettings& settings, const AppTraits& traits, ContainerPlan& plan) {
    ContainerRequest request;
    std::string error;
    if (settings.request(request, error) && plan_container(request, traits, plan, error)) return true;
    fail(error);
    return false;
}

bool convert(const Runtime& runtime, const fs::path& jdk, const fs::path& apk, const fs::path& jar, const fs::path& log) {
    const std::wstring classpath = (runtime.framework / "axrb-converter.jar").wstring() + host::kPathSeparator + (runtime.framework / "lib" / "*").wstring();
    std::printf("converting its code ...\n");
    std::fflush(stdout);
    // It ends before code from the slower compiler (C2) would pay off.
    const int code = host::run_program(
        {host::java_program(jdk).wstring(), L"-Xmx4g", L"-XX:TieredStopAtLevel=1", L"-cp", classpath, L"com.axrb.converter.Main",
         apk.wstring(), jar.wstring()}, log);
    std::error_code ec;
    if (code == 0 && fs::exists(jar, ec)) return true;
    fail("cannot convert the app's code, see " + show(log));
    return false;
}

// Whether `folder` can become the container's by renaming it. An app may write
// to its expansion files, so none of them may also be a file somewhere else.
bool can_move(const fs::path& folder, const ContainerStore& store, const std::string& name) {
    const auto no = [](const fs::path& what, const std::string& why) {
        return fail("cannot move " + show(what) + ": " + why), false;
    };
    std::error_code ec;
    if (!fs::is_directory(fs::symlink_status(folder, ec))) return no(folder, "it is no folder");
    if (!host::same_volume(folder, store.directory(name))) return no(folder, "the containers are on another volume; --obb copies it");
    fs::recursive_directory_iterator it(folder, ec);
    for (; !ec && it != fs::recursive_directory_iterator(); it.increment(ec)) {
        const fs::file_status status = it->symlink_status(ec);
        if (ec) break;
        const bool link = fs::is_regular_file(status) ? it->hard_link_count(ec) > 1 : !fs::is_directory(status);
        if (link) return no(it->path(), ec ? ec.message() : "it is a link; --obb copies it");
#ifdef _WIN32
        if ((store.obb(name) / it->path().lexically_relative(folder)).native().size() >= MAX_PATH) return no(it->path(), "its path would be too long");
#endif
    }
    return ec ? no(folder, ec.message()) : true;
}

int install(const ContainerStore& store, const Arguments& a, const std::string& file) {
    if (!a.obb.empty() && !a.move_obb.empty()) return fail("--obb or --move-obb, not both");
    const fs::path apk = fs::absolute(widen(file));
    AppTraits traits;
    std::string error;
    if (!read_app_traits(apk.wstring(), traits, error)) return fail(show(apk) + ": " + error);
    if (traits.wrong_abi()) {
        std::string abis;
        for (const std::string& abi : traits.other_abis) abis += (abis.empty() ? "" : ", ") + abi;
        return fail(traits.package + " has native code for " + abis + " only; the runtime runs arm64-v8a");
    }
    const std::string name = a.name.empty() ? traits.package : a.name;
    if (!valid_container_name(name)) return fail("\"" + name + "\" cannot name a container; give one with --name");

    Container c;
    const bool update = store.find(name, c, error) && c.name == name;
    if (!update) c = Container{};
    if (update && c.package != traits.package) return fail(name + " holds " + c.package + "; choose another --name for " + traits.package);
    c.name = name;
    c.package = traits.package;
    c.label = traits.label;
    c.version_name = traits.version_name;
    c.version_code = traits.version_code;
    c.settings.override_with(a.settings);
    ContainerPlan plan;
    if (!checked_plan(c.settings, traits, plan)) return kFailed;
    if (traits.launcher_activity.empty() && c.settings.activity.empty())
        return fail(traits.package + " has no launcher activity; name one with --launch");

    Runtime runtime;
    if (!find_runtime(runtime)) return kFailed;
    const auto jdk = find_jdk(a.jdk);
    if (!jdk) return kFailed;

    std::error_code ec;
    fs::create_directories(store.directory(name), ec);
    if (ec) return fail(show(store.directory(name)) + ": " + ec.message());
    const Held held = hold(store, name);
    if (!held) return in_use(name);

    fs::path obb;  // to be moved
    if (!a.move_obb.empty()) {
        obb = fs::absolute(a.move_obb).lexically_normal();
        if (!obb.has_filename()) obb = obb.parent_path();
        if (!can_move(obb, store, name)) return kFailed;
    }
    const fs::path next = store.staging(name);
    fs::remove_all(next, ec);
    fs::create_directories(next, ec);
    std::printf("%s %s (%s)\n", update ? "updating" : "installing", name.c_str(), show(apk.filename()).c_str());
    fs::copy_file(apk, next / "base.apk", ec);
    if (ec) return fail("cannot copy the APK: " + ec.message());
    if (!a.obb.empty()) {
        std::printf("copying %s (--move-obb takes it without a copy) ...\n", narrow(a.obb).c_str());
        std::fflush(stdout);
        fs::copy(a.obb, next / "obb", fs::copy_options::recursive, ec);
        if (ec) return fail("cannot copy " + narrow(a.obb) + ": " + ec.message());
    }
    c.converter = converter_version(runtime);
    const bool converted = convert(runtime, *jdk, next / "base.apk", next / "app.jar", store.directory(name) / "convert.log");
    if (!converted || !store.commit(c, error, obb)) {
        fs::remove_all(next, ec);
        return converted ? fail(error) : kFailed;
    }
    if (!plan.code_cache) fs::remove_all(store.code_cache(name), ec);
    std::printf("installed %s (%s %s)\n", name.c_str(), c.label.empty() ? c.package.c_str() : c.label.c_str(), c.version_name.c_str());
    return 0;
}

std::string json(const std::string& text) {
    std::string out = "\"";
    for (const char ch : text) {
        const auto c = static_cast<unsigned char>(ch);
        if (c == '"' || c == '\\') out += {'\\', ch};
        else if (c < 0x20) {
            char escape[8];
            snprintf(escape, sizeof escape, "\\u%04x", c);
            out += escape;
        } else out += ch;
    }
    return out + "\"";
}
std::string json(const std::vector<std::string>& list) {
    std::string out = "[";
    for (const std::string& s : list) out += (out.size() > 1 ? ", " : "") + json(s);
    return out + "]";
}

int list(const ContainerStore& store, bool as_json) {
    const std::vector<Container> all = store.list();
    if (as_json) {
        std::string out = "[";
        for (const Container& c : all)
            out += std::string(out.size() > 1 ? ",\n " : "") + "{\"name\": " + json(c.name) + ", \"package\": " + json(c.package) + ", \"label\": " +
                   json(c.label) + ", \"version\": " + json(c.version_name) + ", \"running\": " + (running(store, c.name) ? "true" : "false") + "}";
        std::printf("%s]\n", out.c_str());
        return 0;
    }
    for (const Container& c : all)
        std::printf("%-40s %-24s %-12s%s\n", c.name.c_str(), c.label.c_str(), c.version_name.c_str(), running(store, c.name) ? " running" : "");
    if (all.empty()) std::printf("no containers in %s\n", show(store.root()).c_str());
    return 0;
}

int info(const ContainerStore& store, const Arguments& a, const std::string& what) {
    Container c;
    std::string error;
    fs::path apk;
    std::error_code ec;
    const bool installed = store.find(what, c, error);
    if (installed) apk = store.apk(c.name);
    else if (fs::is_regular_file(widen(what), ec)) apk = widen(what);
    else return fail(error);
    AppTraits t;
    if (!read_app_traits(apk.wstring(), t, error)) return fail(show(apk) + ": " + error);
    LaunchSettings settings = c.settings;
    settings.override_with(a.settings);
    ContainerPlan plan;
    if (!checked_plan(settings, t, plan)) return kFailed;
    std::vector<std::string> modules;
    for (const Module* m : plan.modules) modules.push_back(m->name);
    const std::string activity = settings.activity.empty() ? t.launcher_activity : settings.activity;
    const bool runs = !t.wrong_abi() && !activity.empty();
    const std::string size = std::to_string(plan.profile.width) + "x" + std::to_string(plan.profile.height);

    std::vector<std::pair<std::string, std::string>> rows;
    auto text = [&](const char* key, const std::string& value) { rows.emplace_back(key, json(value)); };
    if (installed) {
        text("name", c.name);
        text("directory", show(store.directory(c.name)));
        rows.emplace_back("running", running(store, c.name) ? "true" : "false");
    }
    text("package", t.package);
    text("label", t.label);
    text("version", t.version_name);
    rows.emplace_back("versionCode", std::to_string(t.version_code));
    rows.emplace_back("minSdk", std::to_string(t.min_sdk));
    rows.emplace_back("targetSdk", std::to_string(t.target_sdk));
    text("activity", activity);
    rows.emplace_back("libraries", json(t.libraries));
    rows.emplace_back("otherAbis", json(t.other_abis));
    rows.emplace_back("requiredFeatures", json(t.required_features));
    rows.emplace_back("supported", runs ? "true" : "false");
    text("profile", plan.profile.name);
    rows.emplace_back("modules", json(modules));
    text("modulesReason", plan.reason);
    text("display", display_kind_name(plan.display));
    text("textures", etc2_textures_name(plan.textures));
    text("size", size);
    rows.emplace_back("density", std::to_string(plan.profile.density));
    text("audio", plan.audio ? host::kAudioDevice : "none");
    text("codeCache", plan.code_cache ? "on" : "off");
    if (a.json) {
        std::string out = "{";
        for (const auto& [key, value] : rows) out += std::string(out.size() > 1 ? ",\n " : "") + json(key) + ": " + value;
        std::printf("%s}\n", out.c_str());
    } else {
        for (const auto& [key, value] : rows)
            std::printf("%-18s%s\n", key.c_str(), value.size() > 1 && value[0] == '"' ? value.substr(1, value.size() - 2).c_str() : value.c_str());
    }
    return 0;
}

int set(const ContainerStore& store, const Arguments& a, Container c) {
    c.settings.override_with(a.settings);
    for (const std::string& option : a.cleared) setting(c.settings, option)->clear();
    AppTraits traits;
    ContainerPlan plan;
    std::string error;
    if (!read_app_traits(store.apk(c.name).wstring(), traits, error)) return fail(error);
    if (!checked_plan(c.settings, traits, plan)) return kFailed;
    if (!store.save(c, error)) return fail(error);
    // What starts with the code cache have left is of no use without it, and large.
    std::error_code ec;
    if (const fs::path kept = store.code_cache(c.name); !plan.code_cache && fs::exists(kept, ec)) {
        if (const Held held = hold(store, c.name); held) fs::remove_all(kept, ec);
        if (fs::exists(kept, ec)) return fail("the setting is stored, but " + show(kept) + " is in use; set it again when " + c.name + " has ended");
    }
    return 0;
}

int run(const ContainerStore& store, const Arguments& a, Container c) {
    LaunchSettings settings = c.settings;
    settings.override_with(a.settings);
    AppTraits traits;
    ContainerPlan plan;
    std::string error;
    if (!read_app_traits(store.apk(c.name).wstring(), traits, error)) return fail(error);
    if (!checked_plan(settings, traits, plan)) return kFailed;
    const Held held = hold(store, c.name);
    if (!held) return in_use(c.name);
    Runtime runtime;
    if (!find_runtime(runtime)) return kFailed;
    const auto jdk = find_jdk(a.jdk);
    if (!jdk) return kFailed;
    std::error_code ec;
    if (const std::string now = converter_version(runtime); now != c.converter || !fs::exists(store.jar(c.name), ec)) {
        const fs::path jar = store.directory(c.name) / "app.jar.new";
        if (!convert(runtime, *jdk, store.apk(c.name), jar, store.directory(c.name) / "convert.log")) return kFailed;
        fs::rename(jar, store.jar(c.name), ec);
        c.converter = now;
        std::error_code ignored;  // Code that the app loaded later (jvm.cpp) came from the old converter too.
        fs::remove_all(store.jar(c.name).wstring() + L".loaded", ignored);
        if (ec || !store.save(c, error)) return fail(ec ? ec.message() : error);
    }

    std::vector<std::wstring> command = {runtime.program.wstring(), L"--data", store.data(c.name).wstring(), L"--hle-apk", store.apk(c.name).wstring(),
                                         L"--app-jar", store.jar(c.name).wstring(), L"--jdk", jdk->wstring(), L"--framework",
                                         runtime.framework.wstring(), L"--hle-companion", runtime.companion.wstring()};
    if (fs::exists(store.obb(c.name), ec)) {
        command.push_back(L"--hle-obb");
        command.push_back(store.obb(c.name).wstring());
    }
    for (const std::string& argument : settings.arguments()) command.push_back(widen(argument));
    command.insert(command.end(), a.passed.begin(), a.passed.end());

    int code = kFailed;
    if (!host::run_session(command, store.directory(c.name), *held, a.detach ? store.log(c.name) : fs::path(), code, error)) return fail(error);
    if (a.detach) std::printf("started %s, log in %s\n", c.name.c_str(), show(store.log(c.name)).c_str());
    return code;
}

int stop(const ContainerStore& store, const std::string& name) {
    if (!running(store, name)) return fail(name + " is not running");
    std::string error;
    if (!host::ask_session_to_end(store.directory(name), error)) return fail("cannot reach the session of " + name + ": " + error);
    // The runtime ends an app that does not finish within 20 s itself.
    for (int i = 0; i < 300; ++i) {
        if (!running(store, name)) return 0;
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
    }
    return fail(name + " does not end");
}

int tool(const std::vector<std::wstring>& given) {
    Arguments a;
    if (!parse(given, a)) return kUsage;
    if (a.words.empty()) return usage();
    arun::pkg::UseFastZipReading(true);  // as the runtime it starts
    fs::path root = a.root;
    if (root.empty()) root = host::environment(L"AXRB_CONTAINERS");
    if (root.empty()) root = host::default_root();
    const ContainerStore store(fs::absolute(root));
    const std::string command = a.words[0];
    if (command == "list" && a.words.size() == 1) return list(store, a.json);
    if (a.words.size() != 2) return usage();
    const std::string& what = a.words[1];
    if (command == "install") return install(store, a, what);
    if (command == "info") return info(store, a, what);

    Container c;
    std::string error;
    const bool known = command == "set" || command == "run" || command == "stop" || command == "clear" || command == "uninstall";
    if (!known) return usage();
    if (!store.find(what, c, error)) return fail(error);
    if (command == "run") return run(store, a, c);
    if (command == "stop") return stop(store, c.name);
    if (command == "set") return set(store, a, c);
    if (running(store, c.name)) return in_use(c.name);
    const bool done = command == "clear" ? store.clear_data(c.name, error) : store.remove(c.name, error);
    if (!done) return fail(error);
    std::printf("%s %s\n", command == "clear" ? "cleared" : "uninstalled", c.name.c_str());
    return 0;
}

}  // namespace

#ifdef _WIN32
int wmain(int argc, wchar_t** argv) {
    const struct Utf8Console {
        UINT before = GetConsoleOutputCP();
        Utf8Console() { SetConsoleOutputCP(CP_UTF8); }
        ~Utf8Console() {
            if (before) SetConsoleOutputCP(before);
        }
    } utf8;
    return tool(std::vector<std::wstring>(argv + 1, argv + argc));
}
#else
int main(int argc, char** argv) {
    std::vector<std::wstring> given;
    for (int i = 1; i < argc; ++i) given.push_back(widen(argv[i]));
    return tool(given);
}
#endif
