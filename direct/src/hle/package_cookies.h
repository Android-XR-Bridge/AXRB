#pragma once

// Which package (APK) a resource cookie names. A cookie is the index of a
// resource table in the asset set, in the order tables were added; a package
// whose table is missing or refused takes none, so the cookies of the ones
// after it shift down (with only the app's table added, cookie 0 is the app).
// The framework's Java side also names packages outright, by their usual
// cookies (AssetManager.COOKIE_FRAMEWORK 0, COOKIE_APP 1), for files that no
// table entry leads to; a cookie no table took keeps that meaning.
// Tested alone in tests/hle/package_cookies.cpp.

namespace axrb::hle {

constexpr int kFrameworkPackage = 0;
constexpr int kAppPackage = 1;
constexpr int kPackageCount = 2;

class PackageCookies {
public:
    // Records that the asset set gave `package`'s table `cookie`.
    void bind(int cookie, int package) {
        if (cookie >= 0 && cookie < kPackageCount && package >= 0 && package < kPackageCount) package_[cookie] = package;
    }
    // The package of `cookie`: its table's, else the one it usually names;
    // -1 for a cookie outside the packages.
    int package(int cookie) const {
        if (cookie < 0 || cookie >= kPackageCount) return -1;
        return package_[cookie] >= 0 ? package_[cookie] : cookie;
    }

private:
    int package_[kPackageCount] = {-1, -1};
};

}  // namespace axrb::hle
