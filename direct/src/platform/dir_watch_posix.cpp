// dir_watch.h on other hosts: not there.

#include "dir_watch.h"

namespace axrb::os {

bool DirectoryWatch::supported() { return false; }
std::unique_ptr<DirectoryWatch> DirectoryWatch::open(const std::wstring&) { return nullptr; }
std::wstring path_key(const std::wstring& path) { return path; }
bool file_in_use(const std::wstring&) { return false; }

}  // namespace axrb::os
