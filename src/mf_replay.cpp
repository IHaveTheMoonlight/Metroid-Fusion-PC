// mf_replay.cpp - run replay recording (see mf_replay.h).
//
// Read-only sampling from guest RAM mirrors mf_sax.cpp's layout constants
// (USA/compatible ROMs): game mode, current area/room, Samus position in
// sub-pixels, the room entry's minimap origin and clip size, and the
// sector minimap tilemap in EWRAM. Nothing here writes guest memory.

#include "mf_replay.h"

#include "launcher_ini.h"
#include "recomp_runtime_ui.h"

#include <algorithm>
#include <cstdio>
#include <ctime>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <unordered_set>

extern "C" uint8_t bus_read_u8(uint32_t addr);
extern "C" uint16_t bus_read_u16(uint32_t addr);

namespace {

constexpr std::uint32_t kGameMode = 0x03000BDE;  // gMainGameMode (s16)
constexpr std::int16_t kModeInGame = 1;
constexpr std::int16_t kModeEnding = 9;
constexpr std::uint32_t kCurrentArea = 0x0300002C;
constexpr std::uint32_t kCurrentRoom = 0x0300002D;
constexpr std::uint32_t kCurrentRoomEntry = 0x030000A4;
constexpr std::uint32_t kRoomMapX = kCurrentRoomEntry + 0x0E;
constexpr std::uint32_t kRoomMapY = kCurrentRoomEntry + 0x0F;
constexpr std::uint32_t kClipWidth = 0x030000A0;
constexpr std::uint32_t kClipHeight = 0x030000A2;
constexpr std::uint32_t kSamusData = 0x03001244;
constexpr std::uint32_t kSamusX = kSamusData + 0x16;
constexpr std::uint32_t kSamusY = kSamusData + 0x18;
constexpr std::uint32_t kMinimapData = 0x02034800;
constexpr int kMapDim = 32;
constexpr std::uint16_t kMapEmpty = 0xA0;
constexpr std::uint64_t kTicksPerSample = 15;  // host ticks (~60 Hz)
constexpr std::size_t kMaxSamples = 2000000;

constexpr const char* kRecordItem = "fusion.record_replay";
constexpr const char* kExportItem = "fusion.export_replay";
constexpr const char* kResetItem = "fusion.replay_reset";
constexpr const char* kAreas[7] = {"Main Deck",   "Sector 1 (SRX)", "Sector 2 (TRO)",
                                   "Sector 3 (PYR)", "Sector 4 (AQA)", "Sector 5 (ARC)",
                                   "Sector 6 (NOC)"};

std::string g_config_path;
bool g_enabled = true;
MfReplayData g_data;
std::uint64_t g_ticks = 0;
std::uint64_t g_last_sample_tick = 0;
float g_elapsed = 0.0f;  // in-game seconds sampled so far
bool g_exported_ending = false;
std::size_t g_checkpointed_samples = 0;
bool g_checkpointed_beaten = false;

std::uint8_t r8(std::uint32_t addr) { return bus_read_u8(addr); }
std::uint16_t r16(std::uint32_t addr) { return bus_read_u16(addr); }

std::string trim_text(std::string s) {
    while (!s.empty() && (s.back() == ' ' || s.back() == '\t' || s.back() == '\r'))
        s.pop_back();
    std::size_t i = 0;
    while (i < s.size() && (s[i] == ' ' || s[i] == '\t')) ++i;
    return s.substr(i);
}

bool read_record_enabled() {
    std::ifstream f(g_config_path);
    std::string line;
    bool in_section = false;
    while (std::getline(f, line)) {
        line = trim_text(line);
        if (line.empty() || line[0] == '#' || line[0] == ';') continue;
        if (line[0] == '[') {
            in_section = line == "[MetroidFusion]";
            continue;
        }
        if (!in_section) continue;
        const std::size_t eq = line.find('=');
        if (eq == std::string::npos || trim_text(line.substr(0, eq)) != "record_replay")
            continue;
        return trim_text(line.substr(eq + 1)) != "0";
    }
    return true;  // recording is on unless turned off
}

std::filesystem::path replay_export_path() {
    std::error_code ec;
    std::filesystem::path dir = g_config_path.empty()
                                    ? std::filesystem::current_path(ec)
                                    : std::filesystem::path(g_config_path).parent_path();
    if (dir.empty()) dir = std::filesystem::current_path(ec);
    dir /= "replays";
    std::filesystem::create_directories(dir, ec);
    char stamp[32] = {};
    const std::time_t now = std::time(nullptr);
    std::tm local{};
#if defined(_WIN32)
    localtime_s(&local, &now);
#else
    localtime_r(&now, &local);
#endif
    std::strftime(stamp, sizeof(stamp), "%Y%m%d_%H%M%S", &local);
    return dir / (std::string("replay_") + stamp + ".html");
}

std::filesystem::path checkpoint_path() {
    std::error_code ec;
    std::filesystem::path dir = g_config_path.empty()
                                    ? std::filesystem::current_path(ec)
                                    : std::filesystem::path(g_config_path).parent_path();
    if (dir.empty()) dir = std::filesystem::current_path(ec);
    return dir / "replays" / "current.mfrec";
}

bool write_sample_record(std::ofstream& f, const MfReplaySample& s) {
    char rec[17];
    rec[0] = 'S';
    std::memcpy(rec + 1, &s.t, 4);
    rec[5] = static_cast<char>(s.area);
    rec[6] = static_cast<char>(s.room);
    rec[7] = s.brk ? 1 : 0;
    rec[8] = 0;
    std::memcpy(rec + 9, &s.mx, 4);
    std::memcpy(rec + 13, &s.my, 4);
    f.write(rec, sizeof(rec));
    return static_cast<bool>(f);
}

bool write_map_record(std::ofstream& f, int area,
                      const std::vector<std::uint16_t>& tiles) {
    char rec[2];
    rec[0] = 'M';
    rec[1] = static_cast<char>(area);
    f.write(rec, 2);
    f.write(reinterpret_cast<const char*>(tiles.data()),
            static_cast<std::streamsize>(tiles.size() * sizeof(std::uint16_t)));
    return static_cast<bool>(f);
}

// Appends any not-yet-checkpointed samples (and the latest minimaps) to
// replays/current.mfrec, so quitting mid-run loses at most the tail.
void checkpoint_append() {
    if (g_config_path.empty()) return;
    const auto path = checkpoint_path();
    std::error_code ec;
    std::filesystem::create_directories(path.parent_path(), ec);
    const bool exists = std::filesystem::exists(path, ec);
    std::ofstream f(path, std::ios::binary | std::ios::app);
    if (!f) return;
    if (!exists) {
        char header[8] = {'M', 'F', 'R', '1', 1, 0, 0, 0};
        f.write(header, sizeof(header));
    }
    for (std::size_t i = g_checkpointed_samples; i < g_data.samples.size(); ++i)
        if (!write_sample_record(f, g_data.samples[i])) return;
    if (g_data.beaten && !g_checkpointed_beaten) {
        f.put('B');
        g_checkpointed_beaten = true;
    }
    for (int area = 0; area < 7; ++area)
        if (g_data.has_map[area] &&
            g_data.minimaps[area].size() == 1024 &&
            !write_map_record(f, area, g_data.minimaps[area]))
            return;
    f.close();
    if (f) g_checkpointed_samples = g_data.samples.size();
}

bool export_now() {
    if (g_data.samples.empty()) return false;
    checkpoint_append();
    const auto path = replay_export_path();
    if (!mf_replay_write_html(path.string().c_str(), g_data)) return false;
    std::fprintf(stderr, "[mf_replay] exported %s (%zu samples)\n",
                 path.string().c_str(), g_data.samples.size());
    std::fflush(stderr);
    return true;
}

std::string fmt_time(float seconds) {
    const int total = static_cast<int>(seconds);
    char buf[32];
    std::snprintf(buf, sizeof(buf), "%d:%02d:%02d", total / 3600,
                  (total / 60) % 60, total % 60);
    return buf;
}

const RecompRuntimeUiItem kMenuItems[] = {
    {kRecordItem, "Audio", "Record replay",
     "Record Samus's route through the map while playing. The replay can "
     "be exported below as an animated HTML page (also automatic when the "
     "ending starts).",
     RECOMP_RUNTIME_UI_BOOL, 0, 1, 1, nullptr, 0, nullptr},
    {kExportItem, "Audio", "Export replay (.html)",
     "Write the recorded route so far to replays\\replay_*.html next to "
     "the EXE and open it in a browser.",
     RECOMP_RUNTIME_UI_ACTION, 0, 0, 0, nullptr, 0, nullptr},
    {kResetItem, "Audio", "Start new replay",
     "Clear the recorded route and start again (e.g. for a new run).",
     RECOMP_RUNTIME_UI_ACTION, 0, 0, 0, nullptr, 0, nullptr},
};

}  // namespace

void mf_replay_init(const char* config_path) {
    g_config_path = config_path ? config_path : "";
    g_enabled = read_record_enabled();
    MfReplayData loaded;
    if (mf_replay_read_checkpoint(checkpoint_path().string().c_str(), loaded)) {
        g_data = std::move(loaded);
        g_elapsed = g_data.samples.empty() ? 0.0f : g_data.samples.back().t;
        g_exported_ending = g_data.beaten;
        g_checkpointed_samples = g_data.samples.size();
        g_checkpointed_beaten = g_data.beaten;
        std::fprintf(stderr, "[mf_replay] resumed replay (%zu samples)\n",
                     g_data.samples.size());
        std::fflush(stderr);
    }
}

void mf_replay_reset() {
    g_data = MfReplayData{};
    g_elapsed = 0.0f;
    g_last_sample_tick = 0;
    g_exported_ending = false;
    g_checkpointed_samples = 0;
    g_checkpointed_beaten = false;
    std::error_code ec;
    std::filesystem::remove(checkpoint_path(), ec);
}

const MfReplayData& mf_replay_data() { return g_data; }

bool mf_replay_enabled() { return g_enabled; }

void mf_replay_tick() {
    ++g_ticks;
    const auto mode = static_cast<std::int16_t>(r16(kGameMode));
    if (mode == kModeEnding && !g_exported_ending && !g_data.samples.empty()) {
        g_data.beaten = true;
        g_exported_ending = true;
        export_now();
    }
    if (!g_enabled || mode != kModeInGame) return;
    g_elapsed += 1.0f / 60.0f;
    if (g_ticks - g_last_sample_tick < kTicksPerSample) return;
    g_last_sample_tick = g_ticks;
    if (g_data.samples.size() >= kMaxSamples) return;

    const std::uint8_t area = r8(kCurrentArea);
    if (area >= 7) return;
    const std::uint16_t x = r16(kSamusX);
    const std::uint16_t y = r16(kSamusY);
    float bx = static_cast<float>(x) / 64.0f - 2.0f;
    float by = static_cast<float>(y) / 64.0f - 2.0f;
    if (bx < 0.0f) bx = 0.0f;
    if (by < 0.0f) by = 0.0f;
    MfReplaySample sample;
    sample.t = g_elapsed;
    sample.area = area;
    sample.room = r8(kCurrentRoom);
    sample.mx = std::clamp(static_cast<float>(r8(kRoomMapX)) + bx / 15.0f, 0.0f, 31.99f);
    sample.my = std::clamp(static_cast<float>(r8(kRoomMapY)) + by / 10.0f, 0.0f, 31.99f);
    if (!g_data.samples.empty()) {
        // Death respawns, savestate/file loads, elevators and resumed
        // sessions all teleport Samus: break the trail segment there
        // instead of drawing a line across the map.
        const auto& last = g_data.samples.back();
        const float dx = sample.mx - last.mx;
        const float dy = sample.my - last.my;
        sample.brk = sample.area != last.area || (dx * dx + dy * dy) > 9.0f;
    }
    g_data.samples.push_back(sample);
    if (g_data.samples.size() - g_checkpointed_samples >= 1800)
        checkpoint_append();

    // Keep this sector's latest minimap so the export shows the explored map.
    auto& map = g_data.minimaps[area];
    if (map.size() != static_cast<std::size_t>(kMapDim * kMapDim))
        map.assign(static_cast<std::size_t>(kMapDim * kMapDim), kMapEmpty);
    for (int i = 0; i < kMapDim * kMapDim; ++i)
        map[static_cast<std::size_t>(i)] =
            r16(kMinimapData + 2u * static_cast<std::uint32_t>(i));
    g_data.has_map[area] = true;
}

const void* mf_replay_menu_items(std::size_t* count) {
    if (count) *count = sizeof(kMenuItems) / sizeof(kMenuItems[0]);
    return kMenuItems;
}

int mf_replay_ui_get(const char* key, int* value_out) {
    if (!key || std::strcmp(key, kRecordItem)) return 0;
    if (value_out) *value_out = g_enabled ? 1 : 0;
    return 1;
}

int mf_replay_ui_set(const char* key, int value) {
    if (!key || std::strcmp(key, kRecordItem)) return 0;
    g_enabled = value != 0;
    if (!g_config_path.empty())
        launcher_ini_kv_write(g_config_path.c_str(), "MetroidFusion",
                              "record_replay", g_enabled ? "1" : "0");
    return 1;
}

int mf_replay_ui_enabled(const char*) { return 1; }

int mf_replay_ui_action(const char* key) {
    if (!key) return 0;
    if (!std::strcmp(key, kExportItem)) return export_now() ? 1 : 0;
    if (!std::strcmp(key, kResetItem)) {
        mf_replay_reset();
        return 1;
    }
    return 0;
}

bool mf_replay_write_html(const char* path, const MfReplayData& data) {
    if (!path || !path[0] || data.samples.empty()) return false;
    std::unordered_set<int> rooms;
    bool visited[7] = {};
    for (const auto& s : data.samples) {
        if (s.area < 7) visited[s.area] = true;
        rooms.insert((static_cast<int>(s.area) << 8) | s.room);
    }
    const float duration = data.samples.back().t;

    std::ostringstream sectors;
    sectors << "[";
    bool first_sector = true;
    for (int area = 0; area < 7; ++area) {
        if (!data.has_map[area] || data.minimaps[area].size() != 1024) continue;
        if (!first_sector) sectors << ",";
        first_sector = false;
        sectors << "{\"name\":\"" << kAreas[area] << "\",\"tiles\":[";
        for (int i = 0; i < 1024; ++i) {
            if (i) sectors << ",";
            sectors << data.minimaps[area][static_cast<std::size_t>(i)];
        }
        sectors << "]}";
    }
    sectors << "]";

    std::ostringstream trace;
    trace << "[";
    for (std::size_t i = 0; i < data.samples.size(); ++i) {
        const auto& s = data.samples[i];
        if (i) trace << ",";
        trace << "[" << static_cast<int>(s.t * 10.0f + 0.5f) << ","
              << static_cast<int>(s.area) << ","
              << static_cast<int>(s.mx * 10.0f + 0.5f) << ","
              << static_cast<int>(s.my * 10.0f + 0.5f);
        if (s.brk) trace << ",1";
        trace << "]";
    }
    trace << "]";

    std::ofstream f(path, std::ios::trunc);
    if (!f) return false;
    f << "<!DOCTYPE html>\n<html lang=\"en\"><head><meta charset=\"utf-8\">\n"
      << "<title>Metroid Fusion - run replay</title>\n<style>\n"
      << "body{background:#0b1026;color:#cfe3ff;font-family:system-ui,sans-serif;"
         "margin:24px}h1{font-size:20px}canvas{background:#070b1d;border:1px solid #2a4a8f;"
         "max-width:100%;height:auto}.row{display:flex;gap:8px;flex-wrap:wrap;align-items:center;"
         "margin:10px 0}button{background:#16265c;color:#cfe3ff;border:1px solid #2a4a8f;"
         "border-radius:4px;padding:6px 12px;cursor:pointer}button.on{background:#5a0046}"
         "input[type=range]{flex:1;min-width:200px}select{background:#16265c;color:#cfe3ff}\n"
      << "</style></head><body>\n<h1>Metroid Fusion - run replay"
      << (data.beaten ? " (completed)" : " (in progress)") << "</h1>\n"
      << "<div class=\"row\" id=\"tabs\"></div>\n"
      << "<canvas id=\"cv\" width=\"960\" height=\"640\"></canvas>\n"
      << "<div class=\"row\"><button id=\"play\">Play</button>"
         "<input id=\"scrub\" type=\"range\" min=\"0\" max=\""
      << static_cast<int>(duration * 10.0f + 0.5f)
      << "\" value=\"0\"><span id=\"clock\">0:00:00</span><label>speed "
         "<select id=\"speed\"><option value=\"1\">1x</option><option value=\"10\">10x</option>"
         "<option value=\"60\" selected>60x</option><option value=\"300\">300x</option>"
         "<option value=\"1800\">1800x</option></select></label>"
         "<label><input id=\"follow\" type=\"checkbox\" checked> follow</label></div>\n"
      << "<div id=\"stats\">Duration " << fmt_time(duration) << " - "
      << data.samples.size() << " samples - " << rooms.size()
      << " rooms visited</div>\n"
      << "<script>\nconst SECTORS=" << sectors.str() << ";\n"
      << "const TRACE=" << trace.str() << ";\n"
      << "const EMPTY=0xA0, cv=document.getElementById('cv'), ctx=cv.getContext('2d');\n"
      << "let area=0, curT=0, playing=false, lastTs=0, idx=0;\n"
      << "function fmt(t){t=Math.floor(t/10);return Math.floor(t/3600)+':'+String(Math.floor(t/60)%60).padStart(2,'0')+':'+String(t%60).padStart(2,'0');}\n"
      << "function secAt(t){let a=TRACE[0]?TRACE[0][1]:0;for(const s of TRACE){if(s[0]<=t)a=s[1];else break;}return a;}\n"
      << "function draw(){\n"
      << " const W=cv.width,H=cv.height;ctx.fillStyle='#070b1d';ctx.fillRect(0,0,W,H);\n"
      << " const sec=SECTORS[area];if(!sec){ctx.fillStyle='#8fb0e8';ctx.font='20px sans-serif';ctx.fillText('No map captured for this sector',24,40);return;}\n"
      << " const cell=Math.min(W,H)/32, ox=(W-cell*32)/2, oy=(H-cell*32)/2;\n"
      << " for(let y=0;y<32;y++)for(let x=0;x<32;x++){const v=sec.tiles[y*32+x];if((v&0x3FF)===EMPTY)continue;"
         "ctx.fillStyle=((v>>4)%2)?'#2a4a8f':'#355fb4';ctx.fillRect(ox+x*cell,oy+y*cell,cell-1,cell-1);}\n"
      << " ctx.lineWidth=Math.max(1.5,cell*0.09);ctx.lineCap='round';\n"
      << " for(let i=1;i<=idx&&i<TRACE.length;i++){const a=TRACE[i-1],b=TRACE[i];if(a[1]!==area||b[1]!==area||b[4])continue;"
         "ctx.strokeStyle='hsl('+Math.round(300*(a[0]/Math.max(1,TRACE[TRACE.length-1][0])))+',85%,65%)';"
         "ctx.beginPath();ctx.moveTo(ox+a[2]/10*cell,oy+a[3]/10*cell);ctx.lineTo(ox+b[2]/10*cell,oy+b[3]/10*cell);ctx.stroke();}\n"
      << " if(idx<TRACE.length){const s=TRACE[idx];if(s[1]===area){const px=ox+s[2]/10*cell,py=oy+s[3]/10*cell;"
         "ctx.fillStyle='#ffffff';ctx.beginPath();ctx.arc(px,py,Math.max(3,cell*0.3),0,7);ctx.fill();"
         "ctx.fillStyle='#e82800';ctx.beginPath();ctx.arc(px,py,Math.max(1.5,cell*0.16),0,7);ctx.fill();}}\n"
      << "}\n"
      << "function advance(){while(idx<TRACE.length&&TRACE[idx][0]<=curT)idx++;}\n"
      << "function frame(ts){if(!playing)return;const dt=lastTs?(ts-lastTs)/1000:0;lastTs=ts;"
         "curT+=dt*10*parseFloat(document.getElementById('speed').value);advance();"
         "if(document.getElementById('follow').checked&&idx<TRACE.length)area=TRACE[Math.min(idx,TRACE.length-1)][1];"
         "document.getElementById('scrub').value=Math.floor(curT);"
         "document.getElementById('clock').textContent=fmt(curT);markTabs();draw();"
         "if(idx<TRACE.length)requestAnimationFrame(frame);else{playing=false;document.getElementById('play').textContent='Play';}}\n"
      << "const tabs=document.getElementById('tabs');\n"
      << "SECTORS.forEach((s,i)=>{const b=document.createElement('button');b.textContent=s.name;b.onclick=()=>{area=i;markTabs();draw();};b.id='tab'+i;tabs.appendChild(b);});\n"
      << "function markTabs(){SECTORS.forEach((s,i)=>{const b=document.getElementById('tab'+i);if(b)b.className=(i===area?'on':'');});}\n"
      << "document.getElementById('play').onclick=e=>{if(playing){playing=false;e.target.textContent='Play';}"
         "else{if(idx>=TRACE.length){curT=0;idx=0;}playing=true;lastTs=0;e.target.textContent='Pause';requestAnimationFrame(frame);}};\n"
      << "document.getElementById('scrub').oninput=e=>{curT=parseFloat(e.target.value);idx=0;advance();"
         "if(document.getElementById('follow').checked&&idx<TRACE.length)area=TRACE[Math.min(idx,TRACE.length-1)][1];"
         "document.getElementById('clock').textContent=fmt(curT);markTabs();draw();};\n"
      << "if(TRACE.length){area=TRACE[0][1];advance();}markTabs();draw();\n"
      << "</script></body></html>\n";
    f.close();
    return static_cast<bool>(f);
}

bool mf_replay_write_checkpoint(const char* path, const MfReplayData& data) {
    if (!path || !path[0]) return false;
    std::ofstream f(path, std::ios::binary | std::ios::trunc);
    if (!f) return false;
    const char header[8] = {'M', 'F', 'R', '1', 1, 0, 0, 0};
    f.write(header, sizeof(header));
    if (data.beaten) f.put('B');
    for (const auto& s : data.samples)
        if (!write_sample_record(f, s)) return false;
    for (int area = 0; area < 7; ++area)
        if (data.has_map[area] && data.minimaps[area].size() == 1024 &&
            !write_map_record(f, area, data.minimaps[area]))
            return false;
    f.close();
    return static_cast<bool>(f);
}

bool mf_replay_read_checkpoint(const char* path, MfReplayData& out) {
    if (!path || !path[0]) return false;
    std::ifstream f(path, std::ios::binary);
    if (!f) return false;
    char header[8] = {};
    f.read(header, sizeof(header));
    if (!f || header[0] != 'M' || header[1] != 'F' || header[2] != 'R' ||
        header[3] != '1' || header[4] != 1)
        return false;
    MfReplayData data;
    char tag = 0;
    while (f.get(tag)) {
        if (tag == 'B') {
            data.beaten = true;
        } else if (tag == 'S') {
            char rec[16] = {};
            f.read(rec, sizeof(rec));
            if (!f) return false;
            MfReplaySample s;
            std::memcpy(&s.t, rec, 4);
            s.area = static_cast<std::uint8_t>(rec[4]);
            s.room = static_cast<std::uint8_t>(rec[5]);
            s.brk = rec[6] != 0;
            std::memcpy(&s.mx, rec + 8, 4);
            std::memcpy(&s.my, rec + 12, 4);
            if (s.area >= 7) return false;
            data.samples.push_back(s);
            if (data.samples.size() > 4000000) return false;
        } else if (tag == 'M') {
            char area_byte = 0;
            f.get(area_byte);
            const auto area = static_cast<unsigned char>(area_byte);
            if (!f || area >= 7) return false;
            data.minimaps[area].resize(1024);
            f.read(reinterpret_cast<char*>(data.minimaps[area].data()), 2048);
            if (!f) return false;
            data.has_map[area] = true;
        } else {
            return false;
        }
    }
    if (!f.eof()) return false;
    out = std::move(data);
    return true;
}
