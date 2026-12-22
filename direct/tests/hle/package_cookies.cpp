// Resource cookies to packages (src/hle/package_cookies.h).
#include "hle/package_cookies.h"

#include <cstdio>

int main() {
    using namespace axrb::hle;
    int failures = 0;
    const auto check = [&](bool ok, const char* what) {
        if (ok) return;
        std::printf("FAIL: %s\n", what);
        ++failures;
    };
    {  // Both tables: cookies are the package indices.
        PackageCookies c;
        c.bind(0, kFrameworkPackage);
        c.bind(1, kAppPackage);
        check(c.package(0) == kFrameworkPackage && c.package(1) == kAppPackage, "both tables");
    }
    {  // Only the app's table (no or refused framework table): it took cookie
       // 0, and COOKIE_APP (1) still names the app.
        PackageCookies c;
        c.bind(0, kAppPackage);
        check(c.package(0) == kAppPackage, "app-only: cookie 0 is the app");
        check(c.package(1) == kAppPackage, "app-only: COOKIE_APP is the app");
    }
    {  // Only the framework's table.
        PackageCookies c;
        c.bind(0, kFrameworkPackage);
        check(c.package(0) == kFrameworkPackage && c.package(1) == kAppPackage, "framework-only");
    }
    {  // No table at all: the packages' files are still served by their usual cookies.
        PackageCookies c;
        check(c.package(0) == kFrameworkPackage && c.package(1) == kAppPackage, "no tables");
    }
    {  // Nothing outside the packages, and bad bindings are dropped.
        PackageCookies c;
        c.bind(2, kAppPackage);
        c.bind(-1, kAppPackage);
        c.bind(0, 2);
        c.bind(1, -1);
        check(c.package(-1) == -1 && c.package(2) == -1 && c.package(1 << 30) == -1, "out of range");
        check(c.package(0) == kFrameworkPackage && c.package(1) == kAppPackage, "bad bindings ignored");
    }
    if (failures) return 1;
    std::puts("PACKAGE_COOKIES_PASS");
}
