// The fake RinCast server as a program:
//
//   axrb-rincast-fake-server [--socket <path>] [--shm <path>] [--eye <w>x<h>] [--hz <rate>]
//       [--formats bgra8,rgba16f,rgba8] [--prefer <format>] [--still] [--at <x>,<z>] [--hands] [--no-headset]
//       [--release-ms <ms>] [--drop-every <n>] [--seconds <n>] [--until-bye]
//
// It tells what comes on stdout, and at the end how much of it: exit code 1 if
// the client did something the protocol does not allow.

#include "fake_server.h"

#include <cstdio>
#include <cstdlib>
#include <cstring>

int main(int argc, char** argv) {
    FakeOptions o;
    o.config = FakeOptions::default_config();
    o.verbose = true;
    const char* path = std::getenv(RCAX_SOCKET_ENV);
    o.path = path && *path ? path : RCAX_DEFAULT_SOCKET_PATH;
    double seconds = 0;
    bool until_bye = false;
    const char* const formats[] = {"", "bgra8", "rgba16f", "rgba8"};
    for (int i = 1; i < argc; ++i) {
        const std::string a = argv[i];
        const char* v = i + 1 < argc ? argv[i + 1] : "";
        if (a == "--socket") o.path = v, ++i;
        else if (a == "--shm") o.shm = v, ++i;
        else if (a == "--eye" && std::sscanf(v, "%ux%u", &o.config.eye_width, &o.config.eye_height) == 2) ++i;
        else if (a == "--hz") o.config.refresh_rate = static_cast<float>(std::atof(v)), ++i;
        else if (a == "--release-ms") o.release_ms = std::atof(v), ++i;
        else if (a == "--drop-every") o.drop_every = std::atoi(v), ++i;
        else if (a == "--seconds") seconds = std::atof(v), ++i;
        else if (a == "--formats" || a == "--prefer") {
            uint32_t mask = 0;
            for (uint32_t f = 1; f < 4; ++f)
                if (("," + std::string(v) + ",").find("," + std::string(formats[f]) + ",") != std::string::npos) {
                    mask |= 1u << f;
                    if (a == "--prefer") o.config.preferred_format = f;
                }
            o.config.formats |= mask;
            ++i;
        } else if (a == "--still") o.still = true;
        else if (a == "--at" && std::sscanf(v, "%f,%f", &o.x, &o.z) == 2) ++i;
        else if (a == "--hands") o.config.flags |= RCAX_CONFIG_HAND_TRACKING;
        else if (a == "--no-headset") o.config.flags &= ~static_cast<uint32_t>(RCAX_CONFIG_HEADSET_CONNECTED);
        else if (a == "--until-bye") until_bye = true;
        else {
            std::printf("unknown argument %s\n", argv[i]);
            return 2;
        }
    }
    FakeServer server(o);
    if (!server.start()) return 2;
    std::printf("fake server: listening on %s\n", o.path.c_str());
    std::fflush(stdout);
    const auto end = [&](const FakeServer::Seen& s) { return until_bye && s.byes + s.lost > 0; };
    server.wait_for(end, seconds > 0 ? std::chrono::milliseconds(static_cast<int64_t>(seconds * 1000)) : std::chrono::milliseconds(std::chrono::hours(24)));
    const FakeServer::Seen s = server.look();
    server.stop();
    std::printf("fake server: done: %zu hellos, %zu swapchains, %zu frames, %zu haptics, %d byes, %d lost, %zu errors, %zu problems\n", s.hellos.size(), s.registered.size(),
                s.frames.size(), s.haptics.size(), s.byes, s.lost, s.errors.size(), s.problems.size());
    return s.problems.empty() && s.errors.empty() ? 0 : 1;
}
