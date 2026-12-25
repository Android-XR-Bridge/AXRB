// The declarative half of the container: which device, modules and display an
// app gets (container_plan.h), the profiles and their properties, the store
// of installed apps (container_store.h), and input scripts (input_script.h).
#include "hle/container_plan.h"
#include "hle/container_store.h"
#include "hle/input_script.h"

#include "arun/zip_reader.h"

#include <cstdio>
#include <fstream>
#include <set>

using namespace axrb::hle;
namespace fs = std::filesystem;

namespace {

int failures = 0;
#define CHECK(condition) \
    ((condition) ? void() : (std::printf("FAIL line %d: %s\n", __LINE__, #condition), void(++failures)))

ContainerPlan planned(const AppTraits& app, const ContainerRequest& request = {}) {
    ContainerPlan plan;
    std::string error;
    const bool ok = plan_container(request, app, plan, error);
    if (!ok) std::printf("plan: %s\n", error.c_str());
    CHECK(ok);
    return plan;
}
std::string refused(const ContainerRequest& request) {
    ContainerPlan plan;
    std::string error;
    CHECK(!plan_container(request, {}, plan, error));
    return error;
}

void plain_apps() {
    AppTraits app;
    app.package = "com.example.app";
    ContainerPlan plan = planned(app);
    CHECK(plan.profile.name == "desktop" && plan.modules.empty() && plan.display == DisplayKind::kWindow && plan.audio && !plan.sized);

    app.portrait = true;
    CHECK(planned(app).profile.name == "phone");
    ContainerRequest r;
    r.profile = "desktop";
    CHECK(planned(app, r).profile.name == "desktop");
    app.portrait = false;

    // Phone apps name VR features they can do without.
    app.features = {"android.hardware.vr.headtracking", "oculus.software.handtracking"};
    CHECK(planned(app).modules.empty());

    r = {};
    r.width = 640, r.height = 480, r.density = 120;
    r.display = DisplayKind::kHeadless;
    r.audio = "none";
    plan = planned(app, r);
    CHECK(plan.sized && plan.profile.width == 640 && plan.profile.height == 480 && plan.profile.density == 120);
    CHECK(plan.display == DisplayKind::kHeadless && !plan.audio);
}

void bad_requests() {
    ContainerRequest r;
    r.profile = "toaster";
    CHECK(refused(r).find("desktop") != std::string::npos);  // names the ones there are
    r = {};
    r.module = "nonsense";
    CHECK(refused(r).find("nonsense") != std::string::npos);
    r = {};
    r.density = 5000;
    CHECK(!refused(r).empty());
    r = {};
    r.audio = "loud";
    CHECK(!refused(r).empty());
    int w = 0, h = 0;
    CHECK(parse_size("1280x800", w, h) && w == 1280 && h == 800);
    for (const char* bad : {"", "x", "1280", "1280x", "x800", "1280x800x", "-5x800", "10x10", "99999x800", "1280 x800"}) CHECK(!parse_size(bad, w, h));
}

void xr_apps() {
    AppTraits quest;
    quest.categories = {"android.intent.category.LAUNCHER", "com.oculus.intent.category.VR"};
    AppTraits openxr;
    openxr.libraries = {"libmain.so", "libopenxr_loader.so"};
    AppTraits required;
    required.features = required.required_features = {"android.hardware.vr.headtracking"};
#if AXRB_HLE_XR
    for (const AppTraits& app : {quest, openxr, required}) {
        const ContainerPlan plan = planned(app);
        CHECK(plan.has_module("xr") && plan.profile.name == "quest3" && plan.display == DisplayKind::kNone);
        CHECK(!plan.reason.empty());
    }
    ContainerRequest r;
    r.module = "none";
    ContainerPlan plan = planned(quest, r);
    CHECK(plan.modules.empty() && plan.profile.name == "desktop" && plan.display == DisplayKind::kWindow);
    // The module without its device, and the device's screen in a window.
    r = {};
    r.profile = "desktop";
    CHECK(planned(quest, r).has_module("xr") && planned(quest, r).profile.name == "desktop");
    r = {};
    r.display = DisplayKind::kWindow;
    CHECK(planned(quest, r).display == DisplayKind::kWindow);
    r = {};
    r.module = "xr";
    CHECK(planned({}, r).has_module("xr"));
#else
    for (const AppTraits& app : {quest, openxr, required}) CHECK(planned(app).modules.empty() && planned(app).profile.name == "desktop");
    CHECK(find_module("xr") == nullptr);
#endif
}

void profiles() {
    std::set<std::string> names;
    for (const DeviceProfile& p : device_profiles()) {
        CHECK(names.insert(p.name).second);
        std::set<std::string> keys;
        bool sdk = false, model = false;
        for (const auto& [key, value] : system_properties(p)) {
            CHECK(keys.insert(key).second);
            sdk |= key == "ro.build.version.sdk" && value == std::to_string(kAndroidSdk);
            model |= key == "ro.product.model" && value == p.model;
        }
        CHECK(sdk && model);
    }
    // The core's own devices know nothing of a headset.
    for (const DeviceProfile& p : {desktop_profile(), phone_profile()}) {
        const std::string features = feature_list(p);
        for (const char* word : {"vr.", "oculus", "xr."}) CHECK(features.find(word) == std::string::npos);
        for (const auto& [key, value] : system_properties(p)) CHECK(key.find("oculus") == std::string::npos && value.find("Quest") == std::string::npos);
    }
}

void traits() {
    AppTraits app;
    CHECK(!app.wrong_abi());  // Java only
    app.other_abis = {"x86_64"};
    CHECK(app.wrong_abi());
    app.libraries = {"libmain.so"};
    CHECK(!app.wrong_abi() && app.has_library("libmain.so") && !app.has_library("main"));
}

void names() {
    for (const char* good : {"com.example.app", "a", "Game-2_b", "9lives", "com1x.app", "console"}) CHECK(valid_container_name(good));
    for (const char* bad : {"", ".", "..", ".hidden", "a/b", "a\\b", "a:b", "C:", "a b", "app.", "nul", "NUL.txt", "com1.example", "lpt9", "-x", "\xc3\xa9"})
        CHECK(!valid_container_name(bad));
    CHECK(!valid_container_name(std::string(200, 'a')));
}

void records() {
    Container c;
    c.name = "one";
    c.package = "com.example.app";
    c.label = "A = \"B\"\nversion_code=9";  // must stay one line
    c.version_name = "1.0";
    c.version_code = 1ll << 40;
    c.settings.size = "640x480";
    Container back;
    back.name = "one";
    CHECK(read_record(write_record(c), back));
    CHECK(back.name == "one" && back.package == c.package && back.version_code == 1ll << 40 && back.settings.size == "640x480");
    CHECK(back.label == "A = \"B\"version_code=9" && back.settings.profile.empty());
    CHECK(read_record("package=x\r\nfrom_the_future=1\r\nno equals\r\n", back) && back.package == "x");
    CHECK(!read_record("", back) && !read_record("label=x\n", back));

    LaunchSettings s;
    s.profile = "phone", s.size = "640x480";
    LaunchSettings o;
    o.size = "800x600", o.audio = "none";
    s.override_with(o);
    CHECK((s.arguments() == std::vector<std::string>{"--profile", "phone", "--size", "800x600", "--audio", "none"}));
    ContainerRequest r;
    std::string error;
    CHECK(s.request(r, error) && r.width == 800 && r.audio == "none" && r.module == "auto");
    s.density = "12x";
    CHECK(!s.request(r, error));
    s.density.clear(), s.display = "hologram";
    CHECK(!s.request(r, error) && error.find("hologram") != std::string::npos);
}

void write(const fs::path& path, const std::string& text) {
    fs::create_directories(path.parent_path());
    std::ofstream(path, std::ios::binary) << text;
}
std::string read(const fs::path& path) {
    std::ifstream file(path, std::ios::binary);
    return {std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>()};
}

void store() {
    const fs::path root = fs::temp_directory_path() / ("axrb-container-core-test-" + std::to_string(std::hash<std::string>()(__TIME__ __DATE__)));
    fs::remove_all(root);
    const ContainerStore store(root);
    CHECK(store.list().empty());
    std::string error;
    Container c;
    CHECK(!store.find("one", c, error) && !error.empty());
    CHECK(!store.find("..", c, error));

    c = {};
    c.name = "one";
    c.package = "com.example.app";
    write(store.staging("one") / "base.apk", "v1");
    CHECK(store.commit(c, error) && read(store.apk("one")) == "v1" && !fs::exists(store.staging("one")));
    write(store.data("one") / "file", "saved");
    write(store.staging("one") / "base.apk", "v2");
    c.version_code = 2;
    CHECK(store.commit(c, error) && read(store.apk("one")) == "v2" && read(store.data("one") / "file") == "saved");
    CHECK(!fs::exists(store.directory("one") / "app.old"));
    // Without anything staged the installed version stays.
    CHECK(!store.commit(c, error) && read(store.apk("one")) == "v2");

    Container found;
    CHECK(store.find("one", found, error) && found.version_code == 2);
    CHECK(store.find("com.example.app", found, error) && found.name == "one");
    c.name = "two";
    write(store.staging("two") / "base.apk", "v1");
    CHECK(store.commit(c, error) && store.list().size() == 2 && store.list()[1].name == "two");
    CHECK(!store.find("com.example.app", found, error));  // which one?

    CHECK(store.clear_data("one", error) && !fs::exists(store.data("one")) && fs::exists(store.apk("one")));
    CHECK(store.remove("one", error) && !fs::exists(store.directory("one")) && store.list().size() == 1);
    write(root / "stranger" / "file", "not a container");
    CHECK(!store.remove("stranger", error) && fs::exists(root / "stranger" / "file"));
    CHECK(!store.remove("..", error) && fs::exists(root));
    fs::remove_all(root);
}

// Expansion files are gigabytes that may be nowhere else: whatever goes wrong, they are somewhere.
void expansion_files() {
    const fs::path root = fs::temp_directory_path() / ("axrb-container-obb-test-" + std::to_string(std::hash<std::string>()(__TIME__ __DATE__)));
    fs::remove_all(root);
    const ContainerStore store(root / "store");
    const fs::path given = root / "given", app = store.directory("one") / "app", old = store.directory("one") / "app.old";
    std::string error;
    Container c, found;
    c.name = "one";
    c.package = "com.example.app";
    const auto stage = [&](const char* version) { write(store.staging("one") / "base.apk", version); };

    // Nothing staged: neither a first installation nor an update takes the folder.
    write(given / "sub" / "main.obb", "first");
    CHECK(!store.commit(c, error, given) && read(given / "sub" / "main.obb") == "first" && !fs::exists(app));
    stage("v1");
    CHECK(store.commit(c, error, given) && read(store.obb("one") / "sub" / "main.obb") == "first" && !fs::exists(given));
    write(given / "main.obb", "second");
    CHECK(!store.commit(c, error, given) && read(given / "main.obb") == "second" && read(store.obb("one") / "sub" / "main.obb") == "first");

    // An update keeps them, takes another folder, or fails and changes nothing.
    stage("v2");
    CHECK(store.commit(c, error) && read(store.apk("one")) == "v2" && read(store.obb("one") / "sub" / "main.obb") == "first");
    stage("v3");
    c.version_code = 3;
    CHECK(!store.commit(c, error, root / "missing") && error.find("missing") != std::string::npos);
    CHECK(read(store.apk("one")) == "v2" && read(store.obb("one") / "sub" / "main.obb") == "first" && store.find("one", found, error) && found.version_code == 0);
    fs::create_directories(store.directory("one") / "container.new");  // the record cannot be written
    stage("v3");
    CHECK(!store.commit(c, error, given) && read(given / "main.obb") == "second");
    CHECK(read(store.apk("one")) == "v2" && read(store.obb("one") / "sub" / "main.obb") == "first");
    stage("v3");
    CHECK(!store.commit(c, error) && read(store.obb("one") / "sub" / "main.obb") == "first");
    fs::remove(store.directory("one") / "container.new");
    stage("v3");
    CHECK(store.commit(c, error, given) && read(store.obb("one") / "main.obb") == "second" && !fs::exists(store.obb("one") / "sub") && !fs::exists(old));

    // Cut short before the new version was in place, and before it had the files.
    fs::rename(app, old);
    stage("v4");
    CHECK(store.commit(c, error) && read(store.apk("one")) == "v4" && read(store.obb("one") / "main.obb") == "second");
    fs::rename(app, old);
    write(store.apk("one"), "v5");
    stage("v6");
    CHECK(store.commit(c, error) && read(store.apk("one")) == "v6" && read(store.obb("one") / "main.obb") == "second" && !fs::exists(old));

    // Staged ones (a copy) replace those it had.
    stage("v7");
    write(store.staging("one") / "obb" / "main.obb", "third");
    CHECK(store.commit(c, error) && read(store.obb("one") / "main.obb") == "third");
    fs::remove_all(root);
}

void scripts() {
    ScriptCommand c;
    bool empty = false;
    std::string error;
    CHECK(parse_script_line("  # comment", c, empty, error) && empty);
    CHECK(parse_script_line("", c, empty, error) && empty);
    CHECK(parse_script_line("tap 10 20.5\r", c, empty, error) && !empty && c.kind == ScriptCommand::kTap && c.numbers[1] == 20.5f);
    CHECK(parse_script_line("type Hello  world ", c, empty, error) && c.text == "Hello  world ");
    CHECK(parse_script_line("key ENTER", c, empty, error) && c.key_code == 66);
    CHECK(parse_script_line("swipe 1 2 3 4 500", c, empty, error) && c.numbers.size() == 5);
    for (const char* bad : {"tap 1", "tap 1 2 3", "tap a b", "key NOPE", "wait -1", "jump", "type", "screenshot"}) {
        error.clear();
        CHECK(!parse_script_line(bad, c, empty, error) && !error.empty());
    }
    CHECK(key_code_for_virtual_key('A') == 29 && key_code_for_virtual_key(0x70) == 131 && key_code_for_virtual_key(0xff) == 0);
}

// An archive of one deflated entry, "a": 1 MiB of zeros in 1033 bytes (1015:1).
std::vector<std::uint8_t> zeros_archive(std::uint32_t declared_size) {
    std::vector<std::uint8_t> data = {0xed, 0xc1, 0x31, 0x01, 0, 0, 0, 0xc2, 0xa0, 0xf5, 0x4f, 0x6d, 0x08, 0x5f, 0xa0};
    data.resize(data.size() + 1016);
    data.insert(data.end(), {0x3e, 0x03});

    std::vector<std::uint8_t> zip;
    const auto put = [&](std::uint64_t value, int bytes) {
        for (int i = 0; i < bytes; ++i) zip.push_back(static_cast<std::uint8_t>(value >> (8 * i)));
    };
    const auto common = [&] {  // version, flags, method, time, CRC, sizes, name and extra lengths
        put(20, 2), put(0, 2), put(8, 2), put(0, 4), put(0xa738ea1c, 4);
        put(data.size(), 4), put(declared_size, 4), put(1, 2), put(0, 2);
    };
    put(0x04034b50, 4), common(), put('a', 1);
    zip.insert(zip.end(), data.begin(), data.end());
    const std::size_t directory = zip.size();
    put(0x02014b50, 4), put(20, 2), common();
    put(0, 2), put(0, 2), put(0, 2), put(0, 4), put(0, 4), put('a', 1);
    const std::size_t directory_size = zip.size() - directory;
    put(0x06054b50, 4), put(0, 4), put(1, 2), put(1, 2);
    put(directory_size, 4), put(directory, 4), put(0, 2);
    return zip;
}

// Games ship entries that are nearly all zeros. Only a ratio that DEFLATE cannot reach is refused.
void compression_ratios() {
    const auto bytes = zeros_archive(1 << 20);
    const auto zip = arun::pkg::ZipReader::FromBytes(bytes, "zeros");
    CHECK(zip.ok());
    if (zip.ok()) {
        const auto* entry = zip->Find("a");
        CHECK(entry);
        if (entry) {
            const auto out = zip->Extract(*entry);
            CHECK(out.ok() && *out == std::vector<std::uint8_t>(1 << 20));
        }
    }
    CHECK(!arun::pkg::ZipReader::FromBytes(zeros_archive(1 << 21), "false size").ok());
}

}  // namespace

int main() {
    plain_apps();
    bad_requests();
    xr_apps();
    profiles();
    traits();
    names();
    records();
    store();
    expansion_files();
    scripts();
    compression_ratios();
    std::printf("container core: %d failure(s)\n", failures);
    return failures != 0;
}
