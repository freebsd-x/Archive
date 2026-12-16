#pragma once

// An archive's list as folders: it says whole paths, "photos/2026/a.jpg".

#include "xkit/file_names.h"
#include <algorithm>
#include <string>
#include <vector>

namespace archive_app {

using files::Entry;

inline std::string parentOf(const std::string& path) {
    const size_t at = path.rfind('/');
    return at == std::string::npos ? std::string{} : path.substr(0, at);
}
inline std::string lastOf(const std::string& path) { return path.substr(path.rfind('/') + 1); }

// What's right in `folder` ("": at the top), folders first, by name. Each has its name
// there, and in `path` the whole one. What the archive has twice is there once: the later.
inline std::vector<Entry> inside(const std::vector<Entry>& all, const std::string& folder) {
    std::vector<Entry> out;
    for (const auto& e : all) {
        if (e.name.size() <= folder.size() || (!folder.empty() && (!e.name.starts_with(folder) || e.name[folder.size()] != '/')) || parentOf(e.name) != folder) continue;
        Entry x = e;
        x.path = e.name;
        x.name = lastOf(e.name);
        out.push_back(std::move(x));
    }
    std::stable_sort(out.begin(), out.end(), [](const Entry& a, const Entry& b) {
        return a.folder() != b.folder() ? a.folder() : files::compareNames(a.name, b.name) < 0;
    });
    size_t n = 0;
    for (size_t i = 0; i < out.size(); ++i) {
        if (i + 1 < out.size() && out[i].path == out[i + 1].path) continue;
        if (n != i) out[n] = std::move(out[i]);
        ++n;
    }
    out.resize(n);
    return out;
}

struct Sum { size_t files = 0; int64_t bytes = 0; bool locked = false; };
inline Sum sum(const std::vector<Entry>& all) {
    Sum s;
    for (const auto& e : all) {
        if (e.folder()) continue;
        ++s.files;
        s.bytes += e.size;
        s.locked = s.locked || e.locked;
    }
    return s;
}

}  // namespace archive_app
