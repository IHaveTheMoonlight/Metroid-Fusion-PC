// mf_update.cpp — Metroid Fusion PC self-update.
//
// The launcher shows the version, an "Update" button and a changelog modal
// (recomp-ui RecompLauncherCUpdater); everything else happens here, on worker
// threads:
//
//   1. check:   GET latest.json from uwucammie.com (short timeout, silent when
//               offline). It lists the release's shipped files with SHA-256.
//   2. stage:   download only files whose hash differs from the installed
//               copy into update/staging/, verifying every hash and size.
//   3. install: only after everything verified, move each in-use file aside
//               (*.old; Windows allows renaming a running exe/DLL) and move
//               the staged file in, the exe last. Any failure rolls back.
//   4. restart: relaunch the exe; the next start deletes the *.old files.
//
// Player data is never touched: saves/, *.ini, *.cfg, *.sav, *.gba and
// *.json are refused even if a manifest lists them, as are absolute paths
// and "..". Nothing is ever deleted except this updater's own leftovers.

#include "launcher_seam.h"
#include "mini_json.h"
#include "sha256.h"   // recomp-ui: recompui_sha256_compute

#include <SDL.h>
#if defined(_WIN32)
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#else
#include <unistd.h>
#endif

#include <algorithm>
#include <cctype>
#include <iterator>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace gbarecomp_seam {

// mf_netplay.cpp
bool mf_http_get(const std::string& url, long timeout_seconds, std::string* body,
                 long* status, std::string* error,
                 void (*on_bytes)(void* ctx, std::size_t bytes) = nullptr,
                 void* ctx = nullptr);
const char* mf_app_version();

namespace {

namespace fs = std::filesystem;
namespace json = gbarecomp::json;

constexpr const char* kManifestUrl =
    "https://www.uwucammie.com/metroid-fusion/downloads/latest.json";
constexpr const char* kDownloadPage = "https://www.uwucammie.com/metroid-fusion/";
constexpr std::uint64_t kMaxFileBytes = 64ull << 20;
constexpr std::uint64_t kMaxTotalBytes = 256ull << 20;

struct FileEntry {
    std::string path;
    std::string sha256;
    std::uint64_t size = 0;
};

struct Manifest {
    std::string version;
    std::string base;   // URL prefix for files[].path
    std::string page;
    std::string notes;  // one entry per line
    std::vector<FileEntry> files;
};

struct Updater {
    std::mutex mu;
    RecompLauncherCUpdateStatus st{};
    Manifest man;
    fs::path dir;
    fs::path exe;
    bool busy = false;
    RecompLauncherCUpdater api{};
} U;

void set_state(int state, const std::string& message, float progress = 0.0f) {
    std::lock_guard<std::mutex> lock(U.mu);
    U.st.state = state;
    U.st.progress = progress;
    std::snprintf(U.st.message, sizeof(U.st.message), "%s", message.c_str());
}

std::vector<int> version_parts(const std::string& v) {
    std::vector<int> out;
    int cur = 0;
    bool any = false;
    for (char ch : v) {
        if (ch >= '0' && ch <= '9') { cur = cur * 10 + (ch - '0'); any = true; }
        else if (ch == '.') { out.push_back(cur); cur = 0; any = false; }
        else break;
    }
    if (any || !out.empty()) out.push_back(cur);
    return out;
}

bool version_newer(const std::string& latest, const std::string& current) {
    std::vector<int> a = version_parts(latest), b = version_parts(current);
    if (a.empty()) return false;
    const std::size_t n = std::max(a.size(), b.size());
    a.resize(n, 0);
    b.resize(n, 0);
    return a > b;
}

std::string lower(std::string s) {
    for (char& c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return s;
}

// Shipped program files only: relative, forward slashes, no traversal, and
// never anything that belongs to the player.
bool path_allowed(const std::string& p) {
    if (p.empty() || p.size() > 200 || p[0] == '/' ) return false;
    for (char c : p) {
        const unsigned char u = static_cast<unsigned char>(c);
        if (c == '\\' || c == ':' || u < 0x20) return false;
    }
    std::string seg;
    for (std::size_t i = 0; i <= p.size(); ++i) {
        if (i == p.size() || p[i] == '/') {
            if (seg.empty() || seg == "." || seg == "..") return false;
            seg.clear();
        } else {
            seg.push_back(p[i]);
        }
    }
    const std::string l = lower(p);
    if (l.rfind("saves/", 0) == 0 || l.rfind("update/", 0) == 0) return false;
    for (const char* ext : {".ini", ".cfg", ".sav", ".gba", ".json", ".old"}) {
        const std::size_t n = std::strlen(ext);
        if (l.size() >= n && l.compare(l.size() - n, n, ext) == 0) return false;
    }
    return true;
}

bool trusted_url(const std::string& url) {
    if (std::getenv("MF_UPDATE_URL")) return true;   // explicit test override
    return url.rfind("https://www.uwucammie.com/", 0) == 0 ||
           url.rfind("https://uwucammie.com/", 0) == 0;
}

std::string url_path_encode(const std::string& p) {
    static const char* hex = "0123456789ABCDEF";
    std::string out;
    for (unsigned char c : p) {
        if (std::isalnum(c) || c == '/' || c == '-' || c == '_' || c == '.' || c == '~') {
            out.push_back(static_cast<char>(c));
        } else {
            out.push_back('%');
            out.push_back(hex[c >> 4]);
            out.push_back(hex[c & 15]);
        }
    }
    return out;
}

std::string sha256_hex(const std::string& data) {
    std::uint8_t digest[32];
    recompui_sha256_compute(reinterpret_cast<const std::uint8_t*>(data.data()),
                            data.size(), digest);
    static const char* hex = "0123456789abcdef";
    std::string out;
    for (std::uint8_t b : digest) { out.push_back(hex[b >> 4]); out.push_back(hex[b & 15]); }
    return out;
}

bool read_whole(const fs::path& p, std::string* out) {
    std::ifstream f(p, std::ios::binary);
    if (!f) return false;
    out->assign(std::istreambuf_iterator<char>(f), std::istreambuf_iterator<char>());
    return true;
}

bool parse_manifest(const std::string& text, Manifest* m, std::string* err) {
    json::Value v;
    if (!json::parse(text, v, err) || !v.is_object()) {
        if (err && err->empty()) *err = "update manifest is not valid JSON";
        return false;
    }
    m->version = v.str("version");
    m->base = v.str("base");
    m->page = v.str("page", kDownloadPage);
    if (m->version.empty() || m->base.empty() || !trusted_url(m->base)) {
        *err = "update manifest is incomplete";
        return false;
    }
    if (m->base.back() != '/') m->base.push_back('/');
    m->notes.clear();
    if (const json::Value* notes = v.get("notes"); notes && notes->is_array()) {
        for (const json::Value& n : notes->array)
            if (n.is_string()) { m->notes += n.string; m->notes += '\n'; }
    }
    m->files.clear();
    std::uint64_t total = 0;
    const json::Value* files = v.get("files");
    if (!files || !files->is_array()) { *err = "update manifest lists no files"; return false; }
    for (const json::Value& f : files->array) {
        FileEntry e;
        e.path = f.str("path");
        e.sha256 = lower(f.str("sha256"));
        const long long size = f.integer("size", -1);
        if (!path_allowed(e.path) || e.sha256.size() != 64 || size < 0 ||
            static_cast<std::uint64_t>(size) > kMaxFileBytes) {
            *err = "update manifest has an unsafe entry: " + e.path;
            return false;
        }
        e.size = static_cast<std::uint64_t>(size);
        total += e.size;
        m->files.push_back(std::move(e));
    }
    if (total > kMaxTotalBytes) { *err = "update is unexpectedly large"; return false; }
    return true;
}

// Delete what a previous install moved aside (the old exe/DLL can only be
// removed once that process has exited) and any abandoned staging.
void cleanup_previous() {
    std::error_code ec;
    const fs::path list = U.dir / "update" / "cleanup.txt";
    std::vector<std::string> keep;   // still locked (old process exiting)
    {
        std::ifstream in(list);
        std::string rel;
        while (std::getline(in, rel)) {
            if (rel.empty()) continue;
            const fs::path p = U.dir / fs::u8path(rel);
            if (p.extension() != ".old") continue;
            fs::remove(p, ec);
            if (ec && fs::exists(p)) keep.push_back(rel);
        }
    }
    if (keep.empty()) {
        fs::remove(list, ec);
    } else {
        std::ofstream out(list, std::ios::trunc);
        for (const std::string& rel : keep) out << rel << "\n";
    }
    fs::remove_all(U.dir / "update" / "staging", ec);
    fs::remove(U.dir / "update", ec);   // only if now empty
}

void check_worker() {
    const char* override_url = std::getenv("MF_UPDATE_URL");
    const std::string url = override_url && *override_url ? override_url : kManifestUrl;
    std::string body, err;
    long status = 0;
    if (!mf_http_get(url, 8, &body, &status, &err) || status != 200) {
        set_state(RECOMP_LAUNCHER_UPDATE_NONE, "");   // offline: stay quiet
        std::fprintf(stderr, "[mf] update check skipped (%s)\n",
                     err.empty() ? ("HTTP " + std::to_string(status)).c_str() : err.c_str());
        std::lock_guard<std::mutex> lock(U.mu);
        U.busy = false;
        return;
    }
    Manifest m;
    if (!parse_manifest(body, &m, &err)) {
        std::fprintf(stderr, "[mf] update check: %s\n", err.c_str());
        set_state(RECOMP_LAUNCHER_UPDATE_NONE, "");
        std::lock_guard<std::mutex> lock(U.mu);
        U.busy = false;
        return;
    }
    const bool newer = version_newer(m.version, mf_app_version());
    std::fprintf(stderr, "[mf] update check: latest %s, running %s%s\n",
                 m.version.c_str(), mf_app_version(), newer ? " (update available)" : "");
    std::lock_guard<std::mutex> lock(U.mu);
    U.man = m;
    std::snprintf(U.st.latest_version, sizeof(U.st.latest_version), "%s", m.version.c_str());
    std::snprintf(U.st.notes, sizeof(U.st.notes), "%s", m.notes.c_str());
    U.st.state = newer ? RECOMP_LAUNCHER_UPDATE_AVAILABLE : RECOMP_LAUNCHER_UPDATE_UP_TO_DATE;
    U.st.message[0] = '\0';
    U.busy = false;
}

struct Applied {
    fs::path dest;
    fs::path old;    // empty if dest did not exist before
};

void rollback(const std::vector<Applied>& done) {
    std::error_code ec;
    for (auto it = done.rbegin(); it != done.rend(); ++it) {
        fs::remove(it->dest, ec);
        if (!it->old.empty()) fs::rename(it->old, it->dest, ec);
    }
}

void install_worker() {
    Manifest m;
    {
        std::lock_guard<std::mutex> lock(U.mu);
        m = U.man;
    }
    std::error_code ec;
    const fs::path staging = U.dir / "update" / "staging";
    fs::remove_all(staging, ec);
    fs::create_directories(staging, ec);
    if (ec) {
        set_state(RECOMP_LAUNCHER_UPDATE_FAILED,
                  "This folder is not writable. Download the new version from the website instead.");
        std::lock_guard<std::mutex> lock(U.mu);
        U.busy = false;
        return;
    }

    // Which files actually changed?
    std::vector<const FileEntry*> todo;
    std::uint64_t total = 0;
    for (const FileEntry& f : m.files) {
        std::string local;
        if (read_whole(U.dir / fs::u8path(f.path), &local) && local.size() == f.size &&
            sha256_hex(local) == f.sha256)
            continue;
        todo.push_back(&f);
        total += f.size;
    }

    auto fail = [&](const std::string& why) {
        fs::remove_all(staging, ec);
        set_state(RECOMP_LAUNCHER_UPDATE_FAILED, why);
        std::fprintf(stderr, "[mf] update failed: %s\n", why.c_str());
        std::lock_guard<std::mutex> lock(U.mu);
        U.busy = false;
    };

    std::uint64_t done_bytes = 0;
    for (std::size_t i = 0; i < todo.size(); ++i) {
        const FileEntry& f = *todo[i];
        char msg[192];
        std::snprintf(msg, sizeof(msg), "Downloading %s (%zu of %zu)", f.path.c_str(),
                      i + 1, todo.size());
        set_state(RECOMP_LAUNCHER_UPDATE_DOWNLOADING, msg,
                  total ? static_cast<float>(done_bytes) / static_cast<float>(total) : 0.0f);
        std::string body, err;
        long status = 0;
        struct Progress { std::uint64_t before, total; } prog{done_bytes, total};
        auto on_bytes = [](void* ctx, std::size_t got) {
            const auto* p = static_cast<const Progress*>(ctx);
            if (!p->total) return;
            std::lock_guard<std::mutex> lock(U.mu);
            U.st.progress = std::min(1.0f, static_cast<float>(p->before + got) /
                                               static_cast<float>(p->total));
        };
        if (!mf_http_get(m.base + url_path_encode(f.path), 180, &body, &status, &err,
                         on_bytes, &prog) ||
            status != 200)
            return fail("Could not download " + f.path + (err.empty() ? "" : ": " + err));
        if (body.size() != f.size || sha256_hex(body) != f.sha256)
            return fail("Downloaded " + f.path + " did not match its checksum. Nothing was changed.");
        const fs::path out = staging / fs::u8path(f.path);
        fs::create_directories(out.parent_path(), ec);
        std::ofstream o(out, std::ios::binary | std::ios::trunc);
        o.write(body.data(), static_cast<std::streamsize>(body.size()));
        o.close();
        if (!o) return fail("Could not write " + f.path + " to disk.");
        done_bytes += f.size;
    }

    // Everything verified: install. The running exe goes last so a failure
    // anywhere before it leaves the old build fully intact after rollback.
    const std::string exe_name = lower(U.exe.filename().u8string());
    std::stable_sort(todo.begin(), todo.end(), [&](const FileEntry* a, const FileEntry* b) {
        return (lower(a->path) == exe_name) < (lower(b->path) == exe_name);
    });
    set_state(RECOMP_LAUNCHER_UPDATE_DOWNLOADING, "Installing", 1.0f);
    std::vector<Applied> applied;
    std::ofstream cleanup(U.dir / "update" / "cleanup.txt", std::ios::app);
    for (const FileEntry* f : todo) {
        const fs::path dest = U.dir / fs::u8path(f->path);
        const fs::path src = staging / fs::u8path(f->path);
        Applied a{dest, {}};
        fs::create_directories(dest.parent_path(), ec);
        if (fs::exists(dest)) {
            a.old = dest;
            a.old += ".old";
            fs::remove(a.old, ec);
            fs::rename(dest, a.old, ec);
            if (ec) {
                rollback(applied);
                return fail("Could not replace " + f->path + ". Close other copies of the game and try again.");
            }
            cleanup << f->path << ".old\n";
        }
        fs::rename(src, dest, ec);
        if (ec) {
            if (!a.old.empty()) { std::error_code e2; fs::rename(a.old, dest, e2); }
            rollback(applied);
            return fail("Could not install " + f->path + ".");
        }
        applied.push_back(a);
    }
    cleanup.close();
    fs::remove_all(staging, ec);
    std::fprintf(stderr, "[mf] update installed: %s (%zu files)\n", m.version.c_str(),
                 todo.size());
    set_state(RECOMP_LAUNCHER_UPDATE_READY,
              todo.empty() ? "Already up to date. Restart to load it."
                           : "Update installed. Restart to play the new version.",
              1.0f);
    std::lock_guard<std::mutex> lock(U.mu);
    U.busy = false;
}

void cb_poll(void*, RecompLauncherCUpdateStatus* out) {
    std::lock_guard<std::mutex> lock(U.mu);
    *out = U.st;
}

void cb_start(void*) {
    {
        std::lock_guard<std::mutex> lock(U.mu);
        if (U.busy || U.man.files.empty()) return;
        U.busy = true;
    }
    set_state(RECOMP_LAUNCHER_UPDATE_DOWNLOADING, "Preparing", 0.0f);
    std::thread(install_worker).detach();
}

void cb_restart(void*) {
#if defined(_WIN32)
    std::wstring cmd = L"\"" + U.exe.wstring() + L"\" --launcher";
    STARTUPINFOW si{};
    si.cb = sizeof(si);
    PROCESS_INFORMATION pi{};
    std::vector<wchar_t> buf(cmd.begin(), cmd.end());
    buf.push_back(L'\0');
    const std::wstring wdir = U.dir.wstring();
    if (CreateProcessW(U.exe.c_str(), buf.data(), nullptr, nullptr, FALSE, 0, nullptr,
                       wdir.c_str(), &si, &pi)) {
        CloseHandle(pi.hThread);
        CloseHandle(pi.hProcess);
        std::_Exit(0);
    }
    set_state(RECOMP_LAUNCHER_UPDATE_FAILED, "Could not restart. Close the launcher and open it again.");
#else
    const std::string exe = U.exe.string();
    execl(exe.c_str(), exe.c_str(), "--launcher", static_cast<char*>(nullptr));
    set_state(RECOMP_LAUNCHER_UPDATE_FAILED, "Could not restart. Close the launcher and open it again.");
#endif
}

void cb_open_page(void*) {
    std::string page;
    {
        std::lock_guard<std::mutex> lock(U.mu);
        page = U.man.page.empty() ? kDownloadPage : U.man.page;
    }
    if (!trusted_url(page)) page = kDownloadPage;
    SDL_OpenURL(page.c_str());
}

fs::path current_exe(const fs::path& dir) {
#if defined(_WIN32)
    wchar_t buf[MAX_PATH * 2];
    const DWORD n = GetModuleFileNameW(nullptr, buf, static_cast<DWORD>(std::size(buf)));
    if (n > 0 && n < std::size(buf)) return fs::path(buf);
    return dir / "MetroidFusionPC.exe";
#else
    std::error_code ec;
    fs::path p = fs::read_symlink("/proc/self/exe", ec);
    return ec ? dir / "MetroidFusionPC" : p;
#endif
}

}  // namespace

void mf_configure_updater(RecompLauncherCGameInfo& gi, const fs::path& directory) {
    static bool started = false;
    U.dir = directory;
    U.exe = current_exe(directory);
    {
        std::lock_guard<std::mutex> lock(U.mu);
        std::snprintf(U.st.current_version, sizeof(U.st.current_version), "%s",
                      mf_app_version());
    }
    U.api.ctx = nullptr;
    U.api.poll = cb_poll;
    U.api.start = cb_start;
    U.api.restart = cb_restart;
    U.api.open_page = cb_open_page;
    gi.updater = &U.api;
    if (started) return;   // the launcher can reopen in one process
    started = true;
    cleanup_previous();
    if (const char* off = std::getenv("MF_NO_UPDATE_CHECK"); off && *off && *off != '0') return;
    {
        std::lock_guard<std::mutex> lock(U.mu);
        U.busy = true;
        U.st.state = RECOMP_LAUNCHER_UPDATE_CHECKING;
    }
    std::thread(check_worker).detach();
}

}  // namespace gbarecomp_seam
