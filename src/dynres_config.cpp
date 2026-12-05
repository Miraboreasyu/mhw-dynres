#include "dynres_config.h"

#include <windows.h>
#include <share.h>
#include <cctype>
#include <cmath>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>

namespace dynres {
namespace {

std::mutex   g_logMx;
std::mutex   g_cfgMx;
std::wstring g_logPathW;
std::wstring g_dllDirW;
std::string  g_dllDirUtf8;
FILE*        g_logFile = nullptr;

struct IniStamp {
    bool          initialized = false;
    bool          exists      = false;
    std::uint32_t mtimeLo     = 0;
    std::uint32_t mtimeHi     = 0;
    std::uint32_t sizeLo      = 0;
    std::uint32_t sizeHi      = 0;

    bool SameAs(const IniStamp& o) const noexcept {
        return initialized == o.initialized && exists == o.exists &&
               mtimeLo == o.mtimeLo && mtimeHi == o.mtimeHi &&
               sizeLo == o.sizeLo && sizeHi == o.sizeHi;
    }
};

IniStamp g_lastIniStamp{};

std::string WideToUtf8(const std::wstring& w) {
    if (w.empty()) return {};
    const int needed = ::WideCharToMultiByte(
        CP_UTF8, 0, w.data(), static_cast<int>(w.size()), nullptr, 0, nullptr, nullptr);
    if (needed <= 0) return ".";
    std::string out(static_cast<std::size_t>(needed), '\0');
    ::WideCharToMultiByte(
        CP_UTF8, 0, w.data(), static_cast<int>(w.size()), &out[0], needed, nullptr, nullptr);
    return out;
}

IniStamp QueryIniStamp(const std::wstring& pathW) noexcept {
    IniStamp s{};
    s.initialized = true;
    WIN32_FILE_ATTRIBUTE_DATA fad{};
    if (::GetFileAttributesExW(pathW.c_str(), GetFileExInfoStandard, &fad) &&
        (fad.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) == 0) {
        s.exists  = true;
        s.mtimeLo = fad.ftLastWriteTime.dwLowDateTime;
        s.mtimeHi = fad.ftLastWriteTime.dwHighDateTime;
        s.sizeLo  = fad.nFileSizeLow;
        s.sizeHi  = fad.nFileSizeHigh;
    }
    return s;
}

bool ReadIniFileContent(const std::wstring& iniPathW, std::string& outContent) {
    outContent.clear();
    FILE* f = _wfsopen(iniPathW.c_str(), L"rb", _SH_DENYNO);
    if (!f) return false;
    std::fseek(f, 0, SEEK_END);
    const long sz = std::ftell(f);
    std::fseek(f, 0, SEEK_SET);
    if (sz > 0 && sz < 131072) {
        outContent.resize(static_cast<std::size_t>(sz));
        const std::size_t got = std::fread(&outContent[0], 1, static_cast<std::size_t>(sz), f);
        outContent.resize(got);
    }
    std::fclose(f);
    return true;
}

void EnsurePaths() {
    if (!g_logPathW.empty()) return;
    wchar_t path[4096]{};
    HMODULE self = nullptr;
    ::GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS |
                         GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                         reinterpret_cast<LPCWSTR>(&EnsurePaths), &self);
    const DWORD len = ::GetModuleFileNameW(self, path, static_cast<DWORD>(sizeof(path) / sizeof(path[0])));
    if (len > 0 && len < sizeof(path) / sizeof(path[0])) {
        wchar_t* slash = std::wcsrchr(path, L'\\');
        if (!slash) slash = std::wcsrchr(path, L'/');
        if (slash) {
            *slash = L'\0';
            g_dllDirW    = path;
            g_logPathW   = g_dllDirW + L"\\mhw_dynres.log";
            g_dllDirUtf8 = WideToUtf8(g_dllDirW);
            return;
        }
    }
    g_dllDirW    = L".";
    g_logPathW   = L"mhw_dynres.log";
    g_dllDirUtf8 = ".";
}

std::wstring DllDirectoryW() {
    std::lock_guard<std::mutex> lk(g_logMx);
    EnsurePaths();
    return g_dllDirW;
}

std::string Trim(std::string s) {
    const char* ws = " \t\r\n";
    const std::size_t a = s.find_first_not_of(ws);
    if (a == std::string::npos) return {};
    const std::size_t b = s.find_last_not_of(ws);
    return s.substr(a, b - a + 1);
}

std::string Upper(std::string s) {
    for (char& c : s) {
        c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
    }
    return s;
}

bool ParseBoolVal(const std::string& v) noexcept {
    const std::string u = Upper(v);
    if (u == "TRUE" || u == "ON" || u == "YES") return true;
    if (u == "FALSE" || u == "OFF" || u == "NO") return false;
    return std::atoi(u.c_str()) != 0;
}

DynResMode ParseModeVal(const std::string& v) noexcept {
    const std::string u = Upper(v);
    if (u == "MENU" || u == "GAME" || u == "AUTO") return DynResMode::Menu;
    if (u == "DYNAMIC" || u == "ALWAYS") return DynResMode::Dynamic;
    if (u == "FIXED_85" || u == "85") return DynResMode::Fixed85;
    if (u == "FIXED_75" || u == "75") return DynResMode::Fixed75;
    if (u == "FIXED" || u == "MANUAL") return DynResMode::FixedCustom;
    return DynResMode::Menu;
}

float ClampF(float v, float lo, float hi) noexcept {
    if (!std::isfinite(v)) return lo;
    if (v < lo) return lo;
    if (v > hi) return hi;
    return v;
}

std::uint32_t ClampU32(int v, std::uint32_t lo, std::uint32_t hi) noexcept {
    if (v < static_cast<int>(lo)) return lo;
    if (v > static_cast<int>(hi)) return hi;
    return static_cast<std::uint32_t>(v);
}

void ApplyKeyValue(const std::string& key, const std::string& val, Config& cfg) {
    if (key == "ENABLED") {
        cfg.enabled = ParseBoolVal(val);
    } else if (key == "MODE" || key == "DYNRESMODE" || key == "DYN_RES_MODE") {
        cfg.mode = ParseModeVal(val);
    } else if (key == "TARGETFPS" || key == "TARGET_FPS") {
        const float f = static_cast<float>(std::atof(val.c_str()));
        cfg.targetFps = (!std::isfinite(f) || f <= 0.0f) ? 0.0f : ClampF(f, 30.0f, 240.0f);
    } else if (key == "MINSCALE" || key == "MIN_SCALE") {
        cfg.minScale = ClampF(static_cast<float>(std::atof(val.c_str())), 0.50f, 1.00f);
    } else if (key == "MINSCALERESOLUTION" || key == "MIN_SCALE_RESOLUTION" || key == "MINSCALERES") {
        cfg.minScaleResolution = ClampF(static_cast<float>(std::atof(val.c_str())), 0.50f, 1.00f);
    } else if (key == "MAXSCALE" || key == "MAX_SCALE") {
        cfg.maxScale = ClampF(static_cast<float>(std::atof(val.c_str())), 0.50f, 1.00f);
    } else if (key == "FIXEDSCALE" || key == "FIXED_SCALE") {
        cfg.fixedScale = ClampF(static_cast<float>(std::atof(val.c_str())), 0.50f, 1.00f);
    } else if (key == "DROPTHRESHOLDPCT" || key == "DROP_THRESHOLD_PCT") {
        cfg.dropThresholdPct = ClampF(static_cast<float>(std::atof(val.c_str())), 70.0f, 99.0f);
    } else if (key == "RECOVERTHRESHOLDPCT" || key == "RECOVER_THRESHOLD_PCT") {
        cfg.recoverThresholdPct = ClampF(static_cast<float>(std::atof(val.c_str())), 50.0f, 95.0f);
    } else if (key == "MAXDROPSTEP" || key == "MAX_DROP_STEP") {
        cfg.maxDropStep = ClampF(static_cast<float>(std::atof(val.c_str())), 0.02f, 0.25f);
    } else if (key == "RECOVERSTEP" || key == "RECOVER_STEP") {
        cfg.recoverStep = ClampF(static_cast<float>(std::atof(val.c_str())), 0.01f, 0.10f);
    } else if (key == "SEVERETHRESHOLDPCT" || key == "SEVERE_THRESHOLD_PCT") {
        cfg.severeThresholdPct = ClampF(static_cast<float>(std::atof(val.c_str())), 100.0f, 200.0f);
    } else if (key == "SEVEREMAXDROPSTEP" || key == "SEVERE_MAX_DROP_STEP") {
        cfg.severeMaxDropStep = ClampF(static_cast<float>(std::atof(val.c_str())), 0.04f, 0.35f);
    } else if (key == "DROPCONFIRMFRAMES" || key == "DROP_CONFIRM_FRAMES") {
        cfg.dropConfirmFrames = ClampU32(std::atoi(val.c_str()), 1U, 15U);
    } else if (key == "DROPCOOLDOWNFRAMES" || key == "DROP_COOLDOWN_FRAMES") {
        cfg.dropCooldownFrames = ClampU32(std::atoi(val.c_str()), 2U, 30U);
    } else if (key == "RECOVERCOOLDOWNFRAMES" || key == "RECOVER_COOLDOWN_FRAMES") {
        cfg.recoverCooldownFrames = ClampU32(std::atoi(val.c_str()), 4U, 180U);
    } else if (key == "KEYTOGGLE" || key == "KEY_TOGGLE" || key == "KEYTOGGLEPLUGIN") {
        cfg.vkTogglePlugin = ParseVirtualKey(val, cfg.vkTogglePlugin);
    } else if (key == "KEYCYCLEMODE" || key == "KEY_CYCLE_MODE" || key == "KEYCYCLEPRESET") {
        cfg.vkCycleMode = ParseVirtualKey(val, cfg.vkCycleMode);
    } else if (key == "KEYRELOAD" || key == "KEY_RELOAD" || key == "KEYRELOADINI") {
        cfg.vkReloadIni = ParseVirtualKey(val, cfg.vkReloadIni);
    } else if (key == "TELEMETRYLOGSEC" || key == "TELEMETRY_LOG_SEC" || key == "LOGINTERVALSEC") {
        cfg.telemetryLogSec = ClampU32(std::atoi(val.c_str()), 0U, 300U);
    } else if (key == "SHOWHUDPILL" || key == "SHOW_HUD_PILL" || key == "HUDPILL" || key == "HUD_PILL") {
        cfg.showHudPill = ParseBoolVal(val);
    }
}

void LogConfigSummary(const char* verb, const Config& cfg) {
    Log("config: %s (enabled=%d mode=%s targetFps=%.0f scale=[%.2f..%.2f] minRes=%.2f fixed=%.2f "
        "thr=[%.0f%%..%.0f%%] step=[%.2f/+%.2f] sev=%.0f%%/%.2f win=[%u/%u/%u] hudPill=%d)",
        verb,
        cfg.enabled ? 1 : 0,
        DynResModeName(cfg.mode),
        cfg.targetFps,
        cfg.minScale,
        cfg.maxScale,
        cfg.minScaleResolution,
        cfg.fixedScale,
        cfg.recoverThresholdPct,
        cfg.dropThresholdPct,
        cfg.maxDropStep,
        cfg.recoverStep,
        cfg.severeThresholdPct,
        cfg.severeMaxDropStep,
        cfg.dropConfirmFrames,
        cfg.dropCooldownFrames,
        cfg.recoverCooldownFrames,
        cfg.showHudPill ? 1 : 0);
}

} // namespace

void FinalizeConfigBounds(Config& cfg) noexcept {
    cfg.targetFps             = (!std::isfinite(cfg.targetFps) || cfg.targetFps <= 0.0f)
                                    ? 0.0f
                                    : ClampF(cfg.targetFps, 30.0f, 240.0f);
    cfg.minScale              = ClampF(cfg.minScale, 0.50f, 1.00f);
    cfg.minScaleResolution    = ClampF(cfg.minScaleResolution, 0.50f, 1.00f);
    cfg.maxScale              = ClampF(cfg.maxScale, 0.50f, 1.00f);
    cfg.fixedScale            = ClampF(cfg.fixedScale, 0.50f, 1.00f);
    cfg.dropThresholdPct      = ClampF(cfg.dropThresholdPct, 70.0f, 99.0f);
    cfg.recoverThresholdPct   = ClampF(cfg.recoverThresholdPct, 50.0f, 95.0f);
    cfg.maxDropStep           = ClampF(cfg.maxDropStep, 0.02f, 0.25f);
    cfg.recoverStep           = ClampF(cfg.recoverStep, 0.01f, 0.10f);
    cfg.severeThresholdPct    = ClampF(cfg.severeThresholdPct, 100.0f, 200.0f);
    cfg.severeMaxDropStep     = ClampF(cfg.severeMaxDropStep, 0.04f, 0.35f);
    cfg.dropConfirmFrames     = ClampU32(static_cast<int>(cfg.dropConfirmFrames), 1U, 15U);
    cfg.dropCooldownFrames    = ClampU32(static_cast<int>(cfg.dropCooldownFrames), 2U, 30U);
    cfg.recoverCooldownFrames = ClampU32(static_cast<int>(cfg.recoverCooldownFrames), 4U, 180U);
    cfg.telemetryLogSec       = ClampU32(static_cast<int>(cfg.telemetryLogSec), 0U, 300U);

    if (cfg.maxScale < cfg.minScale) {
        cfg.maxScale = cfg.minScale;
    }
    if (cfg.minScaleResolution > cfg.maxScale) {
        cfg.minScaleResolution = cfg.maxScale;
    }
    if (cfg.minScaleResolution < 0.50f) {
        cfg.minScaleResolution = 0.50f;
    }
    if (cfg.recoverThresholdPct > cfg.dropThresholdPct - 4.0f) {
        cfg.recoverThresholdPct = ClampF(cfg.dropThresholdPct - 4.0f, 50.0f, 95.0f);
    }
    if (cfg.severeThresholdPct < cfg.dropThresholdPct + 5.0f) {
        cfg.severeThresholdPct = ClampF(cfg.dropThresholdPct + 5.0f, 100.0f, 200.0f);
    }
    if (cfg.severeMaxDropStep < cfg.maxDropStep) {
        cfg.severeMaxDropStep = cfg.maxDropStep;
    }
}

const char* DynResModeName(DynResMode m) noexcept {
    switch (m) {
        case DynResMode::Dynamic:     return "dynamic";
        case DynResMode::Fixed85:     return "fixed_85";
        case DynResMode::Fixed75:     return "fixed_75";
        case DynResMode::FixedCustom: return "fixed";
        case DynResMode::Menu:
        default:                      return "menu";
    }
}

int ParseVirtualKey(const std::string& raw, int fallback) {
    std::string s = Upper(Trim(raw));
    if (s.empty()) return fallback;
    if (s == "NONE" || s == "0") return 0;
    if (s.size() == 1) {
        const char c = s[0];
        if ((c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9')) return static_cast<int>(c);
        if (c == '[') return VK_OEM_4;
        if (c == ']') return VK_OEM_6;
        if (c == '\\') return VK_OEM_5;
        if (c == ';') return VK_OEM_1;
    }
    if (s.size() >= 3 && s[0] == '0' && s[1] == 'X') {
        char* end = nullptr;
        const long v = std::strtol(s.c_str(), &end, 16);
        if (end && *end == '\0' && v > 0 && v < 256) return static_cast<int>(v);
    }
    if (s[0] == 'F' && s.size() <= 3) {
        const int fn = std::atoi(s.c_str() + 1);
        if (fn >= 1 && fn <= 24) return VK_F1 + (fn - 1);
    }
    if (s == "INSERT" || s == "INS") return VK_INSERT;
    if (s == "DELETE" || s == "DEL") return VK_DELETE;
    if (s == "HOME") return VK_HOME;
    if (s == "END") return VK_END;
    if (s == "PGUP" || s == "PAGEUP") return VK_PRIOR;
    if (s == "PGDN" || s == "PAGEDOWN") return VK_NEXT;
    if (s == "PAUSE") return VK_PAUSE;
    char* end = nullptr;
    const long dec = std::strtol(s.c_str(), &end, 10);
    if (end && *end == '\0' && dec > 0 && dec < 256) return static_cast<int>(dec);
    return fallback;
}

const char* VirtualKeyShortLabel(int vk, char outBuf[16]) noexcept {
    if (vk <= 0) {
        std::snprintf(outBuf, 16, "NONE");
        return outBuf;
    }
    if ((vk >= 'A' && vk <= 'Z') || (vk >= '0' && vk <= '9')) {
        outBuf[0] = static_cast<char>(vk);
        outBuf[1] = '\0';
        return outBuf;
    }
    if (vk >= VK_F1 && vk <= VK_F24) {
        std::snprintf(outBuf, 16, "F%d", (vk - VK_F1) + 1);
        return outBuf;
    }
    switch (vk) {
        case VK_INSERT: std::snprintf(outBuf, 16, "INSERT"); return outBuf;
        case VK_DELETE: std::snprintf(outBuf, 16, "DELETE"); return outBuf;
        case VK_HOME:   std::snprintf(outBuf, 16, "HOME");   return outBuf;
        case VK_END:    std::snprintf(outBuf, 16, "END");    return outBuf;
        case VK_PRIOR:  std::snprintf(outBuf, 16, "PGUP");   return outBuf;
        case VK_NEXT:   std::snprintf(outBuf, 16, "PGDN");   return outBuf;
        case VK_PAUSE:  std::snprintf(outBuf, 16, "PAUSE");  return outBuf;
        default: break;
    }
    std::snprintf(outBuf, 16, "0X%02X", vk & 0xFF);
    return outBuf;
}

std::string FormatConfigContent(const Config& inCfg) {
    Config cfg = inCfg;
    FinalizeConfigBounds(cfg);
    char kToggle[16]{};
    char kCycle[16]{};
    char kReload[16]{};
    VirtualKeyShortLabel(cfg.vkTogglePlugin, kToggle);
    VirtualKeyShortLabel(cfg.vkCycleMode, kCycle);
    VirtualKeyShortLabel(cfg.vkReloadIni, kReload);

    char buf[4096]{};
    const int n = std::snprintf(
        buf, sizeof(buf),
        "; ============================================================================\n"
        ";  MHW:I 15.23 GPU-Driven Dynamic Resolution (mhw_dynres.ini)\n"
        ";  Place alongside mhw_dynres.dll in: <MHW Root>\\nativePC\\plugins\\\n"
        ";  Changes saved here auto-reload in-game within ~0.5 seconds!\n"
        "; ============================================================================\n"
        "\n"
        "; Master switch (1 = active, 0 = vanilla passthrough)\n"
        "Enabled=%d\n"
        "\n"
        "; Operating mode: menu | dynamic | fixed_85 | fixed_75 | fixed\n"
        "Mode=%s\n"
        "\n"
        "; Target FPS budget (0 = auto-match in-game Frame Rate cap 30..240)\n"
        "TargetFps=%.0f\n"
        "\n"
        "; Scale bounds (engine requires >= 0.50, 16-pixel width aligned)\n"
        "MinScale=%.2f\n"
        "MinScaleResolution=%.2f\n"
        "MaxScale=%.2f\n"
        "FixedScale=%.2f\n"
        "\n"
        "; Hysteresis thresholds (%% of frame budget)\n"
        "DropThresholdPct=%.0f\n"
        "RecoverThresholdPct=%.0f\n"
        "\n"
        "; Smooth step & settling cooldowns\n"
        "MaxDropStep=%.2f\n"
        "RecoverStep=%.2f\n"
        "SevereThresholdPct=%.0f\n"
        "SevereMaxDropStep=%.2f\n"
        "DropConfirmFrames=%u\n"
        "DropCooldownFrames=%u\n"
        "RecoverCooldownFrames=%u\n"
        "\n"
        "; Hotkeys (when mhw_overlay.dll is loaded, F10 opens the unified Overlay instead of cycling mode)\n"
        "KeyToggle=%s\n"
        "KeyCycleMode=%s\n"
        "KeyReload=%s\n"
        "\n"
        "; Telemetry log interval in mhw_dynres.log (seconds; 0 = manual F11 only)\n"
        "TelemetryLogSec=%u\n"
        "\n"
        "; Unified overlay compact corner HUD pill (0 = hidden by default, 1 = visible)\n"
        "ShowHudPill=%d\n",
        cfg.enabled ? 1 : 0,
        DynResModeName(cfg.mode),
        cfg.targetFps,
        cfg.minScale,
        cfg.minScaleResolution,
        cfg.maxScale,
        cfg.fixedScale,
        cfg.dropThresholdPct,
        cfg.recoverThresholdPct,
        cfg.maxDropStep,
        cfg.recoverStep,
        cfg.severeThresholdPct,
        cfg.severeMaxDropStep,
        cfg.dropConfirmFrames,
        cfg.dropCooldownFrames,
        cfg.recoverCooldownFrames,
        kToggle,
        kCycle,
        kReload,
        cfg.telemetryLogSec,
        cfg.showHudPill ? 1 : 0);
    if (n <= 0) return {};
    return std::string(buf, static_cast<std::size_t>(n < static_cast<int>(sizeof(buf)) ? n : static_cast<int>(sizeof(buf) - 1)));
}

Config ParseConfigContent(const std::string& content) {
    Config cfg{};
    std::size_t p = 0;
    if (content.size() >= 3 &&
        static_cast<unsigned char>(content[0]) == 0xEF &&
        static_cast<unsigned char>(content[1]) == 0xBB &&
        static_cast<unsigned char>(content[2]) == 0xBF) {
        p = 3;
    }
    while (p < content.size()) {
        std::size_t nl = content.find('\n', p);
        if (nl == std::string::npos) nl = content.size();
        const std::string line = Trim(content.substr(p, nl - p));
        p = nl + 1;
        if (line.empty() || line[0] == ';' || line[0] == '#' || line[0] == '[') continue;
        const std::size_t eq = line.find('=');
        if (eq == std::string::npos) continue;
        const std::string key = Upper(Trim(line.substr(0, eq)));
        std::string val = Trim(line.substr(eq + 1));
        const std::size_t semi = val.find(';');
        if (semi != std::string::npos) val = Trim(val.substr(0, semi));
        ApplyKeyValue(key, val, cfg);
    }
    FinalizeConfigBounds(cfg);
    return cfg;
}

void InitLog() {
    std::lock_guard<std::mutex> lk(g_logMx);
    EnsurePaths();
    if (g_logFile) {
        std::fclose(g_logFile);
        g_logFile = nullptr;
    }
    const std::wstring prevPathW = (g_dllDirW.empty() || g_dllDirW == L".")
                                       ? std::wstring(L"mhw_dynres.prev.log")
                                       : (g_dllDirW + L"\\mhw_dynres.prev.log");
    WIN32_FILE_ATTRIBUTE_DATA fad{};
    if (::GetFileAttributesExW(g_logPathW.c_str(), GetFileExInfoStandard, &fad) &&
        (fad.nFileSizeHigh > 0 || fad.nFileSizeLow > 0)) {
        ::MoveFileExW(g_logPathW.c_str(), prevPathW.c_str(),
                      MOVEFILE_REPLACE_EXISTING | MOVEFILE_COPY_ALLOWED);
    }
    g_logFile = _wfsopen(g_logPathW.c_str(), L"w", _SH_DENYNO);
    if (g_logFile) {
        SYSTEMTIME st{};
        ::GetLocalTime(&st);
        std::fprintf(g_logFile, "[%04u-%02u-%02u %02u:%02u:%02u.%03u] mhw_dynres attached (dir=%s)\n",
                     st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute, st.wSecond, st.wMilliseconds,
                     g_dllDirUtf8.c_str());
        std::fflush(g_logFile);
    }
}

void CloseLog() {
    std::lock_guard<std::mutex> lk(g_logMx);
    if (g_logFile) {
        std::fflush(g_logFile);
        std::fclose(g_logFile);
        g_logFile = nullptr;
    }
}

void Log(const char* fmt, ...) {
    std::lock_guard<std::mutex> lk(g_logMx);
    EnsurePaths();
    if (!g_logFile) {
        g_logFile = _wfsopen(g_logPathW.c_str(), L"a", _SH_DENYNO);
    }
    if (g_logFile) {
        SYSTEMTIME st{};
        ::GetLocalTime(&st);
        std::fprintf(g_logFile, "[%02u:%02u:%02u.%03u] ",
                     st.wHour, st.wMinute, st.wSecond, st.wMilliseconds);
        va_list ap;
        va_start(ap, fmt);
        std::vfprintf(g_logFile, fmt, ap);
        va_end(ap);
        std::fputc('\n', g_logFile);
        std::fflush(g_logFile);
    }
}

std::string DllDirectory() {
    std::lock_guard<std::mutex> lk(g_logMx);
    EnsurePaths();
    return g_dllDirUtf8;
}

Config LoadConfig() {
    const std::wstring iniPathW = DllDirectoryW() + L"\\mhw_dynres.ini";
    {
        std::lock_guard<std::mutex> lk(g_cfgMx);
        g_lastIniStamp = QueryIniStamp(iniPathW);
    }
    std::string content;
    if (!ReadIniFileContent(iniPathW, content)) {
        Config cfg{};
        LogConfigSummary("no mhw_dynres.ini; using default dynamic resolution settings", cfg);
        return cfg;
    }
    Config cfg = ParseConfigContent(content);
    LogConfigSummary("loaded mhw_dynres.ini", cfg);
    return cfg;
}

bool SaveConfig(const Config& cfg) {
    const std::wstring iniPathW = DllDirectoryW() + L"\\mhw_dynres.ini";
    const std::string content = FormatConfigContent(cfg);
    if (content.empty()) return false;

    std::lock_guard<std::mutex> lk(g_cfgMx);
    FILE* f = _wfsopen(iniPathW.c_str(), L"wb", _SH_DENYNO);
    if (!f) {
        Log("config: ERROR failed to open mhw_dynres.ini for writing");
        return false;
    }
    const std::size_t written = std::fwrite(content.data(), 1, content.size(), f);
    const bool ok = (written == content.size()) && (std::fflush(f) == 0);
    std::fclose(f);
    if (!ok) {
        Log("config: ERROR failed to write mhw_dynres.ini");
        return false;
    }
    g_lastIniStamp = QueryIniStamp(iniPathW);
    LogConfigSummary("saved mhw_dynres.ini", cfg);
    return true;
}

bool HotReloadConfigIfChanged(Config& ioCfg) {
    const std::wstring iniPathW = DllDirectoryW() + L"\\mhw_dynres.ini";
    const IniStamp curStamp = QueryIniStamp(iniPathW);

    std::lock_guard<std::mutex> lk(g_cfgMx);
    if (g_lastIniStamp.initialized && curStamp.SameAs(g_lastIniStamp)) {
        return false;
    }
    std::string content;
    if (curStamp.exists) {
        if (!ReadIniFileContent(iniPathW, content)) {
            return false;
        }
        ioCfg = ParseConfigContent(content);
    } else {
        ioCfg = Config{};
    }
    g_lastIniStamp = curStamp;
    LogConfigSummary(curStamp.exists ? "hot-reloaded mhw_dynres.ini" : "mhw_dynres.ini removed -> defaults",
                     ioCfg);
    return true;
}

} // namespace dynres
