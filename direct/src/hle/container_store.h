#pragma once
// The apps installed in containers (axrb-container.exe): one directory per
// container below a root, each with everything of its app.
//
//   <root>/<name>/container.txt   what is installed and how it runs
//                 app/            base.apk, app.jar (its converted code), obb/
//                 data/           what the app wrote (axrb-direct --data)
//                 log.txt         the last session run in the background
//
// Only files: starting and stopping sessions is container_tool.cpp's.

#include "container_plan.h"

#include <cstdint>
#include <filesystem>
#include <span>
#include <string>
#include <vector>

namespace axrb::hle {

// How a container runs unless a session asks for something else; empty for
// the runtime's own choice (container_plan.h). Each has its line in the table
// behind launch_settings().
struct LaunchSettings {
    std::string profile;
    std::string module;
    std::string display;
    std::string textures;
    std::string size;
    std::string density;
    std::string audio;
    std::string code_cache;
    std::string activity;

    // The other's settings where it has any.
    void override_with(const LaunchSettings& other);
    // As axrb-direct's options.
    std::vector<std::string> arguments() const;
    // False with an error for values the runtime would refuse.
    bool request(ContainerRequest& request, std::string& error) const;
};

// One of them: what the record, the options and the help call it.
struct LaunchSetting {
    const char* key;     // in container.txt
    const char* option;  // axrb-container's and axrb-direct's
    const char* values;  // for the help
    std::string LaunchSettings::*text;
};
std::span<const LaunchSetting> launch_settings();

struct Container {
    std::string name;  // of the directory
    std::string package, label, version_name;
    int64_t version_code = 0;
    std::string converter;  // which converter made app.jar
    LaunchSettings settings;
};

// A name for a directory: letters, digits, '.', '_' and '-', starting with a
// letter or digit, and nothing Windows treats as a device or trims.
bool valid_container_name(const std::string& name);

// container.txt: "key=value" lines. Unknown keys are ignored, so an older
// tool reads a newer record.
std::string write_record(const Container& container);
bool read_record(const std::string& text, Container& container);

class ContainerStore {
public:
    explicit ContainerStore(std::filesystem::path root) : root_(std::move(root)) {}

    const std::filesystem::path& root() const { return root_; }
    std::filesystem::path directory(const std::string& name) const { return root_ / name; }
    std::filesystem::path apk(const std::string& name) const { return directory(name) / "app" / "base.apk"; }
    std::filesystem::path jar(const std::string& name) const { return directory(name) / "app" / "app.jar"; }
    std::filesystem::path obb(const std::string& name) const { return directory(name) / "app" / "obb"; }
    std::filesystem::path data(const std::string& name) const { return directory(name) / "data"; }
    std::filesystem::path code_cache(const std::string& name) const { return data(name) / "code-cache"; }  // entry.cpp makes it
    std::filesystem::path log(const std::string& name) const { return directory(name) / "log.txt"; }

    // By name, or by package when just one container has it.
    bool find(const std::string& name_or_package, Container& container, std::string& error) const;
    std::vector<Container> list() const;  // by name

    // A new version of an app is put together in staging(), then takes the
    // place of app/ in one step; the app's data stays. Its expansion files are
    // the staged ones, else those in the directory `obb`, which becomes the
    // app's, else the ones it has. The last two may be all there are of them, so
    // they are never in staging(): until the commit they stay where they are.
    std::filesystem::path staging(const std::string& name) const { return directory(name) / "app.new"; }
    bool commit(const Container& container, std::string& error, const std::filesystem::path& obb = {}) const;
    bool save(const Container& container, std::string& error) const;

    // Removes a container, or only what its app wrote. Refuses a directory
    // that is no container.
    bool remove(const std::string& name, std::string& error) const;
    bool clear_data(const std::string& name, std::string& error) const;

private:
    std::filesystem::path root_;
};

}  // namespace axrb::hle
