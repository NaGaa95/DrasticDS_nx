#include <switch.h>
#include <SDL2/SDL.h>
#include <SDL2/SDL_ttf.h>
#include <SDL2/SDL_image.h>

#include <cstdio>
#include <cstring>
#include <cstdlib>
#include <cctype>
#include <cerrno>
#include <cmath>
#include <ctime>
#include <map>
#include <unordered_map>
#include <iterator>
#include <array>
#include <climits>
#include <string>
#include <vector>
#include <algorithm>
#include <functional>
#include <atomic>
#include <mutex>
#include <condition_variable>
#include <deque>
#include <thread>
#include <memory>
#include <unordered_set>
#include <utility>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <unistd.h>
#include <dirent.h>

#include "griddb.h"
#include "forwarder.h"
#include "launcher_update.h"
#include "localization.h"
#include "retroachievements.h"
#include "ui_kit.h"
#include "SwitchStorage.h"
#include "ui_audio.h"
#include "../../source/drastic_dksh.h"
#include "../../source/drastic_background.h"
#include "../../source/drastic_background_files.h"

// SDL uses Xbox button names.
#define BTN_CONFIRM  SDL_CONTROLLER_BUTTON_B
#define BTN_CANCEL   SDL_CONTROLLER_BUTTON_A
#define BTN_X        SDL_CONTROLLER_BUTTON_Y
#define BTN_Y        SDL_CONTROLLER_BUTTON_X

static const char *DATA_DIR    = "sdmc:/switch/drastic";
static const char *LAUNCHER_INI= "sdmc:/switch/drastic/launcher.ini";
static const char *EMU_INI     = "sdmc:/switch/drastic/drastic.ini";
static const char *COVERS_DIR = "sdmc:/switch/drastic/covers";
static const char *CORES_DIR  = "sdmc:/switch/drastic/cores";
static const char *GAMECFG_DIR= "sdmc:/switch/drastic/gamecfg";
static const char *DEF_GAMEDIR= "sdmc:/switch/drastic/games";
static const char *SYSTEM_DIR = "sdmc:/switch/drastic/system";
static const char *USER_DIR   = "sdmc:/switch/drastic/user";
static const char *CACHE_DIR  = "sdmc:/switch/drastic/cache";
static const char *METADATA_INI = "sdmc:/switch/drastic/cache/library_metadata.ini";
static const char *SHADERS_DIR= "sdmc:/switch/drastic/shaders";
static const char *BACKGROUNDS_DIR= "sdmc:/switch/drastic/backgrounds";
static const char *BUNDLED_SHADERS_DIR=
    "sdmc:/switch/drastic/shaders/Bundled";
static const char *LSFG_DIR   = "sdmc:/switch/drastic/lsfg";
static const char *EMU_HOST_DIR = "sdmc:/switch/drastic/.emu";
static const char *LSFG_DLL_FILE =
    "sdmc:/switch/drastic/lsfg/Lossless.dll";
// The folder homebrew with frame generation share: looked in first
static const char *LSFG_SHARED_DLL_FILE = "sdmc:/config/lsfg/Lossless.dll";
static const char *CORE_SO_PATH = "/switch/drastic/cores/libdrastic_arm64.so";
struct KV { std::string k, v; };
struct Store {
  std::vector<KV> kv;
  // Launcher/library files contain thousands of stable-identity keys.  Keep
  // the ordered vector for deterministic serialization, but index lookups so
  // loading and updating the library remains linear instead of quadratic.
  mutable std::unordered_map<std::string,size_t> index;
  mutable size_t indexedSize=SIZE_MAX;
};

static Store g_global;
static Store g_game;
static Store g_titles;
static Store g_metadata;
static Store *g_active = &g_global;
static const char *TITLES_INI = "sdmc:/switch/drastic/titles.ini";

static std::string trim(const std::string &s) {
  size_t a = s.find_first_not_of(" \t\r\n");
  if (a == std::string::npos) return "";
  size_t b = s.find_last_not_of(" \t\r\n");
  return s.substr(a, b - a + 1);
}
static void ensureStoreIndex(const Store &s) {
  if(s.indexedSize==s.kv.size()) return;
  s.index.clear();
  s.index.reserve(s.kv.size());
  for(size_t item=0;item<s.kv.size();item++) s.index[s.kv[item].k]=item;
  s.indexedSize=s.kv.size();
}
static void invalidateStoreIndex(Store &s) {
  s.index.clear();
  s.indexedSize=SIZE_MAX;
}
static const char *storeGet(Store &s, const char *key, const char *def) {
  ensureStoreIndex(s);
  const auto found=s.index.find(key);
  return found==s.index.end()?def:s.kv[found->second].v.c_str();
}
static void storeSet(Store &s, const char *key, const char *val) {
  ensureStoreIndex(s);
  const auto found=s.index.find(key);
  if(found!=s.index.end()){s.kv[found->second].v=val;return;}
  s.kv.push_back({ key, val });
  s.index[s.kv.back().k]=s.kv.size()-1;
  s.indexedSize=s.kv.size();
}
static void storeRemove(Store &s, const char *key) {
  ensureStoreIndex(s);
  const auto found=s.index.find(key);
  if(found==s.index.end())return;
  s.kv.erase(s.kv.begin()+found->second);
  invalidateStoreIndex(s);
}
static bool storeHas(const Store &s, const char *key) {
  ensureStoreIndex(s);
  return s.index.find(key)!=s.index.end();
}
static bool migrateHotkeyDefaults(Store &store) {
  const int version = atoi(storeGet(
      store, "Wrapper/HotkeyDefaultsVersion", "0"));
  if (version >= 3)
    return false;

  if (version < 2 &&
      !strcasecmp(storeGet(store, "Wrapper/HotkeyMenu", ""), "L+R+Minus") &&
      !strcasecmp(storeGet(store, "Wrapper/HotkeyQuit", ""), "L+R+Plus")) {
    storeSet(store, "Wrapper/HotkeyMenu", "L+R+Plus");
    storeSet(store, "Wrapper/HotkeyQuit", "None");
  }
  struct HotkeyDefault {
    const char *key;
    const char *oldValue;
    const char *newValue;
  };
  static const HotkeyDefault saferDefaults[] = {
    {"Wrapper/HotkeySaveState", "L+R+Y",    "L+R+Minus+Y"},
    {"Wrapper/HotkeyLoadState", "L+R+X",    "L+R+Minus+X"},
    {"Wrapper/HotkeyNextSlot",  "L+R+Up",   "L+R+Minus+Up"},
    {"Wrapper/HotkeyPreviousSlot", "L+R+Down", "L+R+Minus+Down"},
    {"Wrapper/HotkeyReset",     "L+R+A",    "L+R+Minus+A"},
  };
  for (const HotkeyDefault &binding : saferDefaults)
    if (!strcasecmp(storeGet(store, binding.key, ""), binding.oldValue))
      storeSet(store, binding.key, binding.newValue);
  storeSet(store, "Wrapper/HotkeyDefaultsVersion", "3");
  return true;
}
static bool normalizeCpuThreads(Store &store) {
  if (!storeHas(store, "Drastic/CpuThreads")) return false;
  const int threads = atoi(storeGet(store, "Drastic/CpuThreads", "3"));
  if (threads >= 1 && threads <= 3) return false;
  storeSet(store, "Drastic/CpuThreads", "3");
  return true;
}
static bool migrateStylusMode(Store &store, bool addDefault) {
  bool changed=false;
  if(!storeHas(store,"Wrapper/StylusMode")){
    if(storeHas(store,"Wrapper/AnalogStylus")){
      const char *legacy=storeGet(store,"Wrapper/AnalogStylus","true");
      const bool enabled=strcasecmp(legacy,"false")&&strcmp(legacy,"0")&&
                         strcasecmp(legacy,"off");
      storeSet(store,"Wrapper/StylusMode",enabled?"stick":"off");
      changed=true;
    }else if(addDefault){
      storeSet(store,"Wrapper/StylusMode","stick");
      changed=true;
    }
  }
  const char *mode=storeGet(store,"Wrapper/StylusMode","stick");
  if(strcmp(mode,"off")&&strcmp(mode,"stick")&&strcmp(mode,"motion")){
    storeSet(store,"Wrapper/StylusMode","stick");
    changed=true;
  }
  if(storeHas(store,"Wrapper/AnalogStylus")){
    storeRemove(store,"Wrapper/AnalogStylus");
    changed=true;
  }
  return changed;
}
static bool migrateLowLatency(Store &store,const char *renderer,bool addDefault) {
  bool changed=false;
  if(!storeHas(store,"Wrapper/LowLatency")){
    const bool vulkan=!strcmp(storeGet(store,"Wrapper/Renderer",renderer),"vk");
    const char *legacy=vulkan?"Wrapper/VulkanLowLatency":"Wrapper/Deko3DLowLatency";
    if(storeHas(store,legacy)||addDefault){
      const std::string value=storeGet(store,legacy,"true");
      storeSet(store,"Wrapper/LowLatency",value.c_str());changed=true;
    }
  }
  for(const char *key:{"Wrapper/VulkanLowLatency","Wrapper/Deko3DLowLatency"})
    if(storeHas(store,key)){storeRemove(store,key);changed=true;}
  return changed;
}

// DraStic's own 3D at twice the resolution, which the GPU's 3D replaces.
static bool migrateHires3D(Store &store) {
  if(!storeHas(store,"Drastic/Hires3D")) return false;
  const bool enabled=!strcmp(storeGet(store,"Drastic/Hires3D","false"),"true");
  if(enabled&&atoi(storeGet(store,"Wrapper/Gpu3DScale","0"))<2) storeSet(store,"Wrapper/Gpu3DScale","2");
  else if(!enabled&&!storeHas(store,"Wrapper/Gpu3DScale")) storeSet(store,"Wrapper/Gpu3DScale","0");
  storeRemove(store,"Drastic/Hires3D");
  return true;
}

static bool retireDSLogoBackground(Store &store) {
  const char *path=storeGet(store,"Wrapper/Background","");
  if(!strncmp(path,"sdmc:",5))path+=5;
  if(strcmp(path,"/switch/drastic/backgrounds/Bundled/DS Logo.png"))return false;
  storeSet(store,"Wrapper/Background","");
  storeRemove(store,"Wrapper/BackgroundCache");
  return true;
}

static bool migrateLauncherSettings(Store &store) {
  bool changed = migrateHotkeyDefaults(store);
  changed = retireDSLogoBackground(store) || changed;
  // Tabs replace the old transient filter, collection and sort controls.
  for(const char *key:{"Wrapper/Theme","Wrapper/SortMode","Library/ActiveCollection","Library/Search"})
    if(storeHas(store,key)){storeRemove(store,key);changed=true;}
  changed = normalizeCpuThreads(store) || changed;
  changed = migrateStylusMode(store,true) || changed;
  changed = migrateLowLatency(store,"deko3d",true) || changed;
  changed = migrateHires3D(store) || changed;

  /* The original launcher option was a boolean whose enabled state rendered
     the UI at 90 degrees. Preserve that exact orientation while replacing it
     with the complete four-way rotation setting. */
  if (!storeHas(store, "Wrapper/LauncherRotation")) {
    const bool portrait = storeHas(store, "Wrapper/LauncherPortrait") &&
        !strcmp(storeGet(store, "Wrapper/LauncherPortrait", "false"), "true");
    storeSet(store, "Wrapper/LauncherRotation", portrait ? "1" : "0");
    changed = true;
  }
  if (storeHas(store, "Wrapper/LauncherPortrait")) {
    storeRemove(store, "Wrapper/LauncherPortrait");
    changed = true;
  }
  const int launcherRotation = atoi(storeGet(
      store, "Wrapper/LauncherRotation", "0"));
  if (launcherRotation < 0 || launcherRotation > 3) {
    storeSet(store, "Wrapper/LauncherRotation", "0");
    changed = true;
  }

  /* Startup boost is now an unconditional host policy, and cheat enablement
     is controlled per title from the in-game overlay. Do not keep obsolete
     global settings that would silently override those policies. */
  if (storeHas(store, "Wrapper/CpuBoost")) {
    storeRemove(store, "Wrapper/CpuBoost");
    changed = true;
  }
  if (storeHas(store, "Drastic/CheatsEnabled")) {
    storeRemove(store, "Drastic/CheatsEnabled");
    changed = true;
  }

  const int version = atoi(storeGet(
      store, "Wrapper/LauncherSettingsVersion", "0"));
  if (version < 1) {
    /* English was the old implicit default. Move that default to Auto while
       preserving every other explicitly selected firmware language. */
    if (!strcmp(storeGet(store, "Drastic/FirmwareLanguage", "1"), "1"))
      storeSet(store, "Drastic/FirmwareLanguage", "-1");
    changed = true;
  }
  if (version < 2) {
    /* Vertical was written into every old profile as the implicit default,
       so migrate that value once while preserving every other layout. */
    if (!storeHas(store, "Wrapper/Layout") ||
        !strcmp(storeGet(store, "Wrapper/Layout", "vertical"), "vertical"))
      storeSet(store, "Wrapper/Layout", "horizontal");
    storeSet(store, "Wrapper/LauncherSettingsVersion", "2");
    changed = true;
  }
  if (version < 3) {
    /* Versions through 1.0.4 exposed native value 0 as "Unlimited", but
       DraStic's real table is 0=50% through 5=Unlimited. Preserve the user's
       old selection before exposing the complete native speed list. */
    if (!strcmp(storeGet(store, "Drastic/FastForwardSpeed", "2"), "0"))
      storeSet(store, "Drastic/FastForwardSpeed", "5");
    storeSet(store, "Wrapper/LauncherSettingsVersion", "3");
    changed = true;
  }
  if (version < 4) {
    storeSet(store, "Wrapper/LauncherSettingsVersion", "4");
    changed = true;
  }
  return changed;
}
static void storeRemovePrefix(Store &s, const char *prefix) {
  const size_t length = strlen(prefix);
  s.kv.erase(std::remove_if(s.kv.begin(), s.kv.end(), [&](const KV &entry) {
    return entry.k.compare(0, length, prefix) == 0;
  }), s.kv.end());
  invalidateStoreIndex(s);
}
static bool recoverAtomicFile(const std::string &path);
static void storeLoad(Store &s, const char *path) {
  s.kv.clear();
  invalidateStoreIndex(s);
  if (!recoverAtomicFile(path)) return;
  FILE *f = fopen(path, "r");
  if (!f) return;
  char line[2048];
  while (fgets(line, sizeof(line), f)) {
    std::string t = trim(line);
    if (t.empty() || t[0] == '#' || t[0] == ';' || t[0] == '[') continue;
    size_t eq = t.find('=');
    if (eq == std::string::npos) continue;
    std::string k = trim(t.substr(0, eq)), v = trim(t.substr(eq + 1));
    if (!k.empty()) s.kv.push_back({ k, v });
  }
  fclose(f);
}

static bool queryRegularFile(const std::string &path, bool &exists) {
  struct stat st{};
  if (stat(path.c_str(), &st) == 0) {
    exists = true;
    return S_ISREG(st.st_mode);
  }
  exists = false;
  return errno == ENOENT;
}

static bool regularFileExists(const std::string &path) {
  bool exists = false;
  return queryRegularFile(path, exists) && exists;
}

// A Lossless.dll in Drastic DS's own folder moves to the shared one, unless one is there already.
static void shareLsfgDll() {
  if(regularFileExists(LSFG_SHARED_DLL_FILE)||!regularFileExists(LSFG_DLL_FILE))return;
  mkdir("sdmc:/config",0777);
  mkdir("sdmc:/config/lsfg",0777);
  if(rename(LSFG_DLL_FILE,LSFG_SHARED_DLL_FILE)==0)rmdir(LSFG_DIR);
}

// Checked at most once a second: the settings screens ask every frame.
static bool lsfgDllInstalled() {
  static bool installed=false;
  static Uint32 checked=0;
  const Uint32 now=SDL_GetTicks();
  if(!checked||now-checked>=1000){
    installed=regularFileExists(LSFG_SHARED_DLL_FILE)||regularFileExists(LSFG_DLL_FILE);
    checked=now?now:1;
  }
  return installed;
}

static bool normalizeLsfgStore(Store &store) {
  bool changed = false;
  if (storeHas(store, "Wrapper/LSFGDllPath")) {
    storeRemove(store, "Wrapper/LSFGDllPath");
    changed = true;
  }
  if (storeHas(store, "Wrapper/LSFGFlowScale")) {
    const double flow = std::strtod(
        storeGet(store, "Wrapper/LSFGFlowScale", "0.25"), nullptr);
    const char *normalized = flow >= 0.75 ? "1" : (flow > 0.375 ? "0.5" : "0.25");
    if (strcmp(storeGet(store, "Wrapper/LSFGFlowScale", "0.25"),
               normalized)) {
      storeSet(store, "Wrapper/LSFGFlowScale", normalized);
      changed = true;
    }
  }
  if (!lsfgDllInstalled() &&
      storeHas(store, "Wrapper/LSFGEnabled") &&
      !strcmp(storeGet(store, "Wrapper/LSFGEnabled", "false"), "true")) {
    storeSet(store, "Wrapper/LSFGEnabled", "false");
    changed = true;
  }
  return changed;
}

static const char *const RA_SWITCHES[][2]={
  {"Achievements/Enabled","false"},{"Achievements/Notifications","true"},{"Achievements/Indicators","true"},
  {"Achievements/Leaderboards","false"},{"Achievements/Encore","false"},
};

static bool retroAchievementsLoggedIn() {
  return storeGet(g_global,"Achievements/Username","")[0]&&
         storeGet(g_global,"Achievements/Token","")[0];
}

// The account and its settings are the same for every game.
static void applyGlobalRetroAchievementsSettings(Store &effective) {
  storeRemovePrefix(effective,"Achievements/");
  for(const auto &entry:RA_SWITCHES)
    storeSet(effective,entry[0],storeGet(g_global,entry[0],entry[1]));
  for(const char *key:{"Achievements/Username","Achievements/Token"})
    storeSet(effective,key,storeGet(g_global,key,""));
  if(!retroAchievementsLoggedIn()) storeSet(effective,"Achievements/Enabled","false");
}

static bool recoverAtomicFile(const std::string &path) {
  const std::string tmp = path + ".tmp";
  const std::string old = path + ".old";
  bool currentExists = false, oldExists = false, tmpExists = false;
  if (!queryRegularFile(path, currentExists) || !queryRegularFile(old, oldExists) ||
      !queryRegularFile(tmp, tmpExists)) return false;
  if (!currentExists && oldExists) {
    if (rename(old.c_str(), path.c_str()) != 0) return false;
    fsdevCommitDevice("sdmc");
    currentExists = true;
    oldExists = false;
  }
  if (tmpExists && remove(tmp.c_str()) != 0) return false;
  if (currentExists && oldExists && remove(old.c_str()) != 0) return false;
  if (tmpExists || oldExists) fsdevCommitDevice("sdmc");
  return true;
}

static bool replaceAtomic(const std::string &path, const std::string &tmp) {
  const std::string old = path + ".old";
  bool hadCurrent = false, oldExists = false, tmpExists = false;
  if (!queryRegularFile(path, hadCurrent) || !queryRegularFile(old, oldExists) ||
      !queryRegularFile(tmp, tmpExists) || !tmpExists) return false;
  if (oldExists && remove(old.c_str()) != 0) return false;
  if (hadCurrent && rename(path.c_str(), old.c_str()) != 0) return false;
  if (rename(tmp.c_str(), path.c_str()) != 0) {
    if (hadCurrent) {
      rename(old.c_str(), path.c_str());
      fsdevCommitDevice("sdmc");
    }
    return false;
  }
  fsdevCommitDevice("sdmc");
  if (hadCurrent && remove(old.c_str()) == 0) fsdevCommitDevice("sdmc");
  return true;
}

static bool writeAtomicText(const std::string &path, const std::string &text) {
  const std::string tmp = path + ".tmp";
  if (!recoverAtomicFile(path)) return false;
  FILE *file = fopen(tmp.c_str(), "wb");
  if (!file) return false;
  bool ok = fwrite(text.data(), 1, text.size(), file) == text.size();
  if (fflush(file) != 0 || fsync(fileno(file)) != 0) ok = false;
  if (fclose(file) != 0) ok = false;
  if (!ok) { remove(tmp.c_str()); return false; }
  if (!replaceAtomic(path, tmp)) { remove(tmp.c_str()); return false; }
  return true;
}

static bool storeSave(Store &s, const char *path) {
  mkdir(DATA_DIR, 0777);
  std::string text = "# DrasticDS_nx launcher\n";
  for (auto &e : s.kv) text += e.k + " = " + e.v + "\n";
  return writeAtomicText(path, text);
}

static bool saveRetroAchievementsSettings() {
  if(!storeSave(g_global,LAUNCHER_INI)) return false;
  // The last launch's configuration has the account too.
  if(!regularFileExists(EMU_INI)) return true;
  Store emulatorConfig;
  storeLoad(emulatorConfig,EMU_INI);
  applyGlobalRetroAchievementsSettings(emulatorConfig);
  return storeSave(emulatorConfig,EMU_INI);
}

static bool migrateFastForwardProfiles() {
  DIR *directory = opendir(GAMECFG_DIR);
  if (!directory) return errno == ENOENT;

  bool success = true;
  while (dirent *entry = readdir(directory)) {
    const char *extension = strrchr(entry->d_name, '.');
    if (!extension || strcasecmp(extension, ".ini")) continue;

    const std::string path = std::string(GAMECFG_DIR) + "/" + entry->d_name;
    Store profile;
    storeLoad(profile, path.c_str());
    if (strcmp(storeGet(profile, "Drastic/FastForwardSpeed", "2"), "0"))
      continue;
    storeSet(profile, "Drastic/FastForwardSpeed", "5");
    if (!storeSave(profile, path.c_str())) success = false;
  }
  closedir(directory);
  return success;
}

static const char *iniGet(const char *key, const char *def) {
  if (g_active == &g_game)
    return storeHas(g_game,key) ? storeGet(g_game,key,def) : storeGet(g_global,key,def);
  return storeGet(*g_active, key, def);
}
static void iniSet(const char *key, const char *val) { storeSet(*g_active, key, val); }

enum OType { OT_CHOICE, OT_RANGE, OT_SUBMENU, OT_TEXT,
             OT_HOTKEY, OT_STATUS, OT_SHADER, OT_BACKGROUND, OT_DATETIME, OT_ACTION };
struct Choice { const char *label, *val; };
struct Opt {
  const char *label;
  const char *key;
  OType type;
  const Choice *ch; int nch;
  int lo, hi, step;
  const char *def;
  int sub;
  const char *gateKey;
  const char *gateOff;
};
#define O_CHOICE(l,k,c,d)      { l, k, OT_CHOICE, c, (int)(sizeof(c)/sizeof(*c)), 0,0,0, d, 0, nullptr, nullptr }
#define O_RANGE(l,k,lo,hi,s,d) { l, k, OT_RANGE,  nullptr,0, lo,hi,s, d, 0, nullptr, nullptr }
#define O_SUB(l,scr)           { l, nullptr, OT_SUBMENU, nullptr,0, 0,0,0, nullptr, scr, nullptr, nullptr }
#define O_CHOICEG(l,k,c,d,gk,go) { l, k, OT_CHOICE, c, (int)(sizeof(c)/sizeof(*c)), 0,0,0, d, 0, gk, go }
#define O_RANGEG(l,k,lo,hi,s,d,gk,go) { l, k, OT_RANGE, nullptr,0, lo,hi,s, d, 0, gk, go }
#define O_TEXT(l,k,d)          { l, k, OT_TEXT, nullptr,0, 0,0,0, d, 0, nullptr, nullptr }
#define O_HOTKEY(l,k,d)        { l, k, OT_HOTKEY, nullptr,0, 0,0,0, d, 0, nullptr, nullptr }
#define O_HOTKEYG(l,k,d,gk,go) { l, k, OT_HOTKEY, nullptr,0, 0,0,0, d, 0, gk, go }
#define O_STATUS(l)            { l, nullptr, OT_STATUS, nullptr,0, 0,0,0, nullptr, 0, nullptr, nullptr }
#define O_SHADER(l,k,d)        { l, k, OT_SHADER, nullptr,0, 0,0,0, d, 0, nullptr, nullptr }
#define O_BACKGROUND(l,k,d)    { l, k, OT_BACKGROUND, nullptr,0, 0,0,0, d, 0, nullptr, nullptr }
#define O_DATETIMEG(l,k,d,gk,go) { l, k, OT_DATETIME, nullptr,0, 0,0,0, d, 0, gk, go }
#define O_ACTION(l,k)           { l, k, OT_ACTION, nullptr,0, 0,0,0, nullptr, 0, nullptr, nullptr }

static char g_autoFirmwareLanguage[32] = "Auto (English)";

static void updateAutoFirmwareLanguageLabel() {
  const char *resolved = "English";
  if (R_SUCCEEDED(setInitialize())) {
    u64 languageCode = 0;
    SetLanguage language = SetLanguage_ENUS;
    const Result getResult = setGetSystemLanguage(&languageCode);
    const Result convertResult = R_SUCCEEDED(getResult)
        ? setMakeLanguage(languageCode, &language) : getResult;
    if (R_SUCCEEDED(getResult) && R_SUCCEEDED(convertResult)) {
      switch (language) {
        case SetLanguage_JA: resolved = "Japanese"; break;
        case SetLanguage_ENUS:
        case SetLanguage_ENGB: resolved = "English"; break;
        case SetLanguage_FR:
        case SetLanguage_FRCA: resolved = "French"; break;
        case SetLanguage_DE: resolved = "German"; break;
        case SetLanguage_IT: resolved = "Italian"; break;
        case SetLanguage_ES:
        case SetLanguage_ES419: resolved = "Spanish"; break;
        case SetLanguage_KO: resolved = "Korean"; break;
        default: break; /* Unsupported DS language: English fallback. */
      }
    }
    setExit();
  }
  snprintf(g_autoFirmwareLanguage, sizeof(g_autoFirmwareLanguage),
           "Auto (%s)", resolved);
}

static const Choice C_backend[]  = { {"Deko3D (native)","deko3d"}, {"Vulkan (NVK)","vk"}, {"OpenGL (NVC0)","gl"},
                                     {"Zink (OpenGL on NVK)","zink"} };
static const Choice C_bool[]     = { {"Off","false"}, {"On","true"} };
static const Choice C_gpu3d[]    = { {"Off","0"}, {"2x (512x384)","2"}, {"3x (768x576)","3"}, {"4x (1024x768)","4"},
                                     {"5x (1280x960)","5"}, {"6x (1536x1152)","6"} };
static const Choice C_backgroundFit[] = { {"Contain","contain"}, {"Fill","fill"}, {"Stretch","stretch"} };
static const Choice C_lsfgMode[] = { {"Adaptive","adaptive"}, {"Fixed","fixed"} };
static const Choice C_lsfgMult[] = { {"2x","2"}, {"3x","3"}, {"4x","4"} };
static const Choice C_lsfgTarget[] = { {"Auto","0"}, {"60 FPS","60"} };
static const Choice C_lsfgFlow[] = { {"Quarter (recommended)","0.25"},
                                     {"Half","0.5"},
                                     {"Full","1"} };
static const Choice C_layout[]   = { {"Vertical","vertical"}, {"Horizontal","horizontal"},
                                     {"Top screen only","top"}, {"Touch screen only","bottom"},
                                     {"Hybrid (top large)","hybrid_top"}, {"Hybrid (touch large)","hybrid_bottom"},
                                     {"Custom","custom"} };
static const Choice C_rotation[] = { {"0 degrees","0"}, {"90 degrees","1"}, {"180 degrees","2"}, {"270 degrees","3"} };
  static const Choice C_filter[]   = { {"Nearest","nearest"}, {"Linear","linear"},
                                     {"Quilez smooth","quilez"}, {"Scanline","scanline"},
                                     {"Scale2x","scale2x"}, {"HQ2x","hq2x"}, {"FXAA","fxaa"},
                                     {"FXAA high quality","fxaa_hq"}, {"SMAA","smaa"},
                                     {"Custom shader","custom"} };
static const Choice C_latency[]  = { {"Low","0"}, {"Balanced","1"}, {"High compatibility","2"}, {"Maximum","3"} };
static const Choice C_micSource[] = { {"Simulated noise","noise"},
                                      {"External microphone","external"} };
static const Choice C_micLevel[] = { {"Low","0"}, {"Normal","1"}, {"High","2"}, {"Maximum","3"} };
static const Choice C_threads[]  = { {"1","1"}, {"2","2"}, {"3 (recommended)","3"} };
static const Choice C_frameskipType[] = { {"Automatic","0"}, {"Fixed","1"}, {"Aggressive","2"}, {"Maximum","3"} };
static const Choice C_ffSpeed[]  = { {"50%","0"}, {"150%","1"},
                                     {"200%","2"}, {"300%","3"},
                                     {"400%","4"}, {"Unlimited","5"} };
static const Choice C_autofire[] = { {"Slow","0"}, {"Normal","2"}, {"Fast","4"}, {"Very fast","7"} };
/* Native DraStic Slot-2 enum. Keep these values aligned with build 109:
 * 0=None, 1=GBA, 2=SRAM, 3=rumble, 4/5=motion accessories. */
static const Choice C_slot2[]    = { {"None","0"}, {"GBA Cart","1"},
                                     {"SRAM Cart","2"}, {"Rumble Pack","3"},
                                     {"Motion Pack (Official)","4"},
                                     {"Motion Pack (Homebrew)","5"} };
static const Choice C_autosave[] = { {"Off","0"}, {"1 minute","60"}, {"5 minutes","300"}, {"10 minutes","600"}, {"30 minutes","1800"} };
static const Choice C_firmwareLanguage[] = { {g_autoFirmwareLanguage,"-1"}, {"Japanese","0"}, {"English","1"}, {"French","2"}, {"German","3"},
                                             {"Italian","4"}, {"Spanish","5"}, {"Korean","6"} };
/* Nintendo DS IPL user-color order and RGB15 palette. The stored values stay
   identical to DraStic's native 0..15 firmware field. */
static const Choice C_firmwareColor[] = {
  {"Gray","0"}, {"Brown","1"}, {"Red","2"}, {"Pink","3"},
  {"Orange","4"}, {"Yellow","5"}, {"Lime green","6"}, {"Green","7"},
  {"Dark green","8"}, {"Sea green","9"}, {"Turquoise","10"}, {"Blue","11"},
  {"Dark blue","12"}, {"Dark purple","13"}, {"Violet","14"}, {"Magenta","15"},
};
static const SDL_Color C_firmwareColorRgb[] = {
  { 99,132,156,255}, {189, 74,  0,255}, {255,  0, 24,255}, {255,140,255,255},
  {255,148,  0,255}, {247,231,  0,255}, {173,255,  0,255}, {  0,255,  0,255},
  {  0,165, 57,255}, { 74,222,140,255}, { 49,189,247,255}, {  0, 90,247,255},
  {  0,  0,148,255}, {140,  0,214,255}, {214,  0,239,255}, {255,  0,148,255},
};
static const Choice C_btn[]      = { {"A","A"},{"B","B"},{"X","X"},{"Y","Y"},{"L","L"},{"R","R"},{"ZL","ZL"},{"ZR","ZR"},
                                     {"Plus","Plus"},{"Minus","Minus"},{"L-Stick","StickL"},{"R-Stick","StickR"},
                                     {"D-Up","Up"},{"D-Down","Down"},{"D-Left","Left"},{"D-Right","Right"},{"None","None"} };
static const Choice C_hotkeyMode[] = { {"Hold","hold"}, {"Toggle","toggle"} };
static const Choice C_stylusMode[] = { {"Off","off"},
                                       {"Right stick","stick"},
                                       {"Motion controls","motion"} };
static const Choice C_gridColumns[] = { {"3","3"}, {"4","4"}, {"5","5"}, {"6","6"}, {"7","7"}, {"8","8"} };
static const Choice C_gridRows[] = { {"1","1"}, {"2","2"}, {"3","3"} };
static const Choice C_startPage[] = { {"Recent","recent"}, {"All games","all"}, {"Favorites","favorites"} };
static const Choice C_uiLanguage[] = { {"System","system"}, {"English","en"}, {"Français","fr"},
                                       {"Deutsch","de"}, {"Español","es"}, {"Italiano","it"},
                                       {"Português","pt"}, {"简体中文","zh-Hans"},
                                       {"繁體中文","zh-Hant"} };

enum { SCR_GRAPHICS, SCR_ENHANCE, SCR_FRAMEGEN, SCR_AUDIO, SCR_EMU,
       SCR_FRAMERATE, SCR_NETWORK, SCR_CONTROLLER, SCR_FIRMWARE, SCR_COUNT };

static const Opt S_graphics[] = {
  O_CHOICE("Renderer",          "Wrapper/Renderer", C_backend, "deko3d"),
  O_CHOICE("Low latency", "Wrapper/LowLatency", C_bool, "true"),
  O_SUB   ("3D and display options...", SCR_ENHANCE),
  O_CHOICE("Screen layout",     "Wrapper/Layout", C_layout, "horizontal"),
  O_ACTION("Custom layout editor...", "Wrapper/CustomLayoutEditor"),
  O_CHOICE("Lock native aspect ratio", "Wrapper/CustomAspectLock", C_bool, "true"),
  O_CHOICE("Swap DS screens",   "Wrapper/SwapScreens", C_bool, "false"),
  O_CHOICE("Rotation",          "Wrapper/Rotation", C_rotation, "0"),
  O_RANGE ("Screen gap",        "Wrapper/ScreenGap", 0, 128, 2, "8"),
  O_CHOICE("Integer scaling",   "Wrapper/IntegerScale", C_bool, "false"),
  O_CHOICE("Drastic filter",       "Wrapper/VideoFilter", C_filter, "nearest"),
  O_SHADER("Custom shader...",     "Wrapper/CustomShader", ""),
  O_BACKGROUND("Background / bezel...", "Wrapper/Background", ""),
  O_CHOICE("Background fit", "Wrapper/BackgroundFit", C_backgroundFit, "contain"),
  O_CHOICE("Show FPS",          "Drastic/ShowFPS", C_bool, "false"),
};
static const Opt S_enhance[] = {
  O_CHOICE("GPU 3D resolution",  "Wrapper/Gpu3DScale", C_gpu3d, "0"),
  O_CHOICE("Threaded 3D",        "Drastic/Threaded3D", C_bool, "false"),
  O_CHOICE("Disable edge marking","Drastic/DisableEdgeMarking", C_bool, "false"),
  O_CHOICE("16-bit color",       "Drastic/Use16BitColor", C_bool, "false"),
  O_CHOICE("Frame blending",     "Drastic/Blend", C_bool, "false"),
  O_CHOICE("Fix main-engine screen", "Drastic/FixMainEngineScreen", C_bool, "false"),
};
static const Opt S_framegen[] = {
  O_CHOICE("LSFG (Deko3D / Vulkan)", "Wrapper/LSFGEnabled", C_bool, "false"),
  O_STATUS("Lossless.dll"),
  O_CHOICEG("Mode", "Wrapper/LSFGMode", C_lsfgMode, "adaptive", "Wrapper/LSFGEnabled", "false"),
  O_CHOICEG("Multiplier", "Wrapper/LSFGMultiplier", C_lsfgMult, "2", "Wrapper/LSFGEnabled", "false"),
  O_CHOICEG("Adaptive target", "Wrapper/LSFGTargetFps", C_lsfgTarget, "0", "Wrapper/LSFGEnabled", "false"),
  O_CHOICEG("Flow resolution", "Wrapper/LSFGFlowScale", C_lsfgFlow,
            "0.25", "Wrapper/LSFGEnabled", "false"),
  O_CHOICEG("Performance mode", "Wrapper/LSFGPerformance", C_bool,
            "true", "Wrapper/LSFGEnabled", "false"),
  O_CHOICE("MAKO Scaler", "Wrapper/MakoScaler", C_bool, "false"),
  O_RANGEG("MAKO Scaler sharpness", "Wrapper/MakoScalerSharpness", 0, 100, 5, "50",
           "Wrapper/MakoScaler", "false"),
  O_CHOICE("MAKO SMAA", "Wrapper/MakoSMAA", C_bool, "false"),
};
static const Opt S_audio[] = {
  O_CHOICE("Sound",             "Drastic/SoundEnabled", C_bool, "true"),
  O_RANGE ("Volume",            "Wrapper/Volume", 0, 100, 5, "100"),
  O_CHOICE("Audio latency",     "Drastic/AudioLatency", C_latency, "2"),
  O_CHOICE("Microphone",           "Drastic/MicEnabled", C_bool, "true"),
  O_CHOICEG("Microphone source", "Wrapper/MicrophoneSource", C_micSource,
            "noise", "Drastic/MicEnabled", "false"),
  O_CHOICEG("Microphone level", "Drastic/MicLevel", C_micLevel, "1", "Drastic/MicEnabled", "false"),
};
static const Opt S_emu[] = {
  O_CHOICE("CPU worker threads", "Drastic/CpuThreads", C_threads, "3"),
  O_CHOICE("Preload ROM",        "Drastic/PreloadRoms", C_bool, "true"),
  O_CHOICE("Auto-trim ROM",      "Drastic/AutoTrim", C_bool, "false"),
  O_CHOICE("Ignore card size limit", "Drastic/IgnoreGamecardLimit", C_bool, "false"),
  O_CHOICE("Always sync RTC", "Drastic/RtcSystemTime", C_bool, "true"),
  O_CHOICE("Custom clock", "Drastic/CustomClockEnable", C_bool, "false"),
  O_DATETIMEG("Custom date and time", "Drastic/CustomClock", "0",
              "Drastic/CustomClockEnable", "false"),
  O_CHOICE("Autosave interval",  "Drastic/AutosaveInterval", C_autosave, "300"),
  O_RANGE ("Default state slot", "Wrapper/StateSlot", 0, 9, 1, "0"),
  O_SUB   ("Nintendo DS firmware profile...", SCR_FIRMWARE),
  O_SUB   ("Frame skip and fast-forward...", SCR_FRAMERATE),
};
static const Opt S_gameplay[] = {
  O_CHOICE("Lua scripts",           "Drastic/LuaEnabled", C_bool, "true"),
  O_CHOICE("Slot-2 accessory",      "Drastic/Slot2Type", C_slot2, "1"),
  O_CHOICE("Savestate backup data", "Drastic/BackupInSavestates", C_bool, "true"),
  O_CHOICE("Raw save-file format",  "Drastic/RawSaveFormat", C_bool, "false"),
};
static const Opt S_controller[] = {
  O_CHOICE("Rumble Pak vibration","Wrapper/Vibration", C_bool, "true"),
  O_CHOICE("Gyro & accelerometer","Wrapper/Motion", C_bool, "true"),
  O_CHOICE("DS A",               "Wrapper/Pad/A", C_btn, "A"),
  O_CHOICE("DS B",               "Wrapper/Pad/B", C_btn, "B"),
  O_CHOICE("DS X",               "Wrapper/Pad/X", C_btn, "X"),
  O_CHOICE("DS Y",               "Wrapper/Pad/Y", C_btn, "Y"),
  O_CHOICE("DS L",               "Wrapper/Pad/L", C_btn, "L"),
  O_CHOICE("DS R",               "Wrapper/Pad/R", C_btn, "R"),
  O_CHOICE("DS Start",           "Wrapper/Pad/Start", C_btn, "Plus"),
  O_CHOICE("DS Select",          "Wrapper/Pad/Select", C_btn, "Minus"),
  O_CHOICE("D-Pad Up",           "Wrapper/Pad/Up", C_btn, "Up"),
  O_CHOICE("D-Pad Down",         "Wrapper/Pad/Down", C_btn, "Down"),
  O_CHOICE("D-Pad Left",         "Wrapper/Pad/Left", C_btn, "Left"),
  O_CHOICE("D-Pad Right",        "Wrapper/Pad/Right", C_btn, "Right"),
  O_CHOICE("Analog stick as D-Pad", "Wrapper/AnalogDpad", C_bool, "true"),
  O_CHOICE("Right stick as A/B/X/Y", "Wrapper/RightStickButtons", C_bool, "false"),
  O_RANGE ("Analog deadzone %",   "Wrapper/AnalogDeadzone", 5, 80, 5, "35"),
  O_CHOICE("Virtual stylus",      "Wrapper/StylusMode", C_stylusMode, "stick"),
  O_CHOICEG("Stylus touch button","Wrapper/AnalogTouchButton", C_btn, "StickR", "Wrapper/StylusMode", "off"),
  O_RANGEG("Stick cursor speed",  "Wrapper/AnalogStylusSpeed", 1, 20, 1, "8", "Wrapper/StylusMode", "=stick"),
  O_RANGEG("Motion sensitivity",  "Wrapper/MotionStylusSensitivity", 1, 20, 1, "10", "Wrapper/StylusMode", "=motion"),
  O_HOTKEYG("Recenter motion stylus", "Wrapper/HotkeyMotionStylusRecenter", "L+R+StickR", "Wrapper/StylusMode", "=motion"),
  O_CHOICE("USB mouse stylus",    "Wrapper/MouseStylus", C_bool, "true"),
  O_HOTKEY("In-game menu",        "Wrapper/HotkeyMenu", "L+R+Plus"),
  O_HOTKEY("Fast-forward hotkey", "Wrapper/HotkeyFastForward", "ZR"),
  O_CHOICE("Fast-forward mode",   "Wrapper/FastForwardMode", C_hotkeyMode, "hold"),
  O_HOTKEY("Swap screens hotkey", "Wrapper/HotkeySwapScreens", "ZL"),
  O_HOTKEY("Microphone hotkey",   "Wrapper/HotkeyMicrophone", "StickL"),
  O_HOTKEY("Auto-fire modifier",  "Wrapper/HotkeyAutoFire", "None"),
  O_HOTKEY("Close/open lid",      "Wrapper/HotkeyLid", "None"),
  O_HOTKEY("Save state",          "Wrapper/HotkeySaveState", "L+R+Minus+Y"),
  O_HOTKEY("Load state",          "Wrapper/HotkeyLoadState", "L+R+Minus+X"),
  O_HOTKEY("Next state slot",     "Wrapper/HotkeyNextSlot", "L+R+Minus+Up"),
  O_HOTKEY("Previous state slot", "Wrapper/HotkeyPreviousSlot", "L+R+Minus+Down"),
  O_HOTKEY("Reset game",          "Wrapper/HotkeyReset", "L+R+Minus+A"),
  O_HOTKEY("Quit to launcher",    "Wrapper/HotkeyQuit", "None"),
};
static const Opt S_framerate[] = {
  O_RANGE ("Frames to skip",     "Drastic/FrameskipValue", 0, 9, 1, "0"),
  O_CHOICE("Frame-skip method",  "Drastic/FrameskipType", C_frameskipType, "0"),
  O_CHOICE("Safe frame skipping","Drastic/FrameskipSafe", C_bool, "false"),
  O_CHOICE("Fast-forward speed", "Drastic/FastForwardSpeed", C_ffSpeed, "2"),
  O_CHOICE("Auto-fire speed",    "Drastic/AutoFireSpeed", C_autofire, "2"),
};
static const Opt S_firmware[] = {
  O_TEXT  ("Nickname",           "Drastic/FirmwareNickname", "Switch"),
  O_CHOICE("Language",           "Drastic/FirmwareLanguage", C_firmwareLanguage, "-1"),
  O_CHOICE("Favorite color",     "Drastic/FirmwareColor", C_firmwareColor, "0"),
  O_RANGE ("Birthday month",     "Drastic/FirmwareBirthdayMonth", 1, 12, 1, "6"),
  O_RANGE ("Birthday day",       "Drastic/FirmwareBirthdayDay", 1, 31, 1, "6"),
};
static const Opt S_launcher[] = {
  O_CHOICE("Language",          "Wrapper/Language",       C_uiLanguage,    "system"),
  O_CHOICE("Launcher rotation", "Wrapper/LauncherRotation", C_rotation,       "0"),
  O_CHOICE("Start page",        "Wrapper/StartPage",      C_startPage,     "recent"),
  O_CHOICE("Games per row",     "Wrapper/GridColumns",    C_gridColumns,   "6"),
  O_CHOICE("Rows per page",     "Wrapper/GridRows",       C_gridRows,      "2"),
  O_CHOICE("Show game titles",  "Wrapper/ShowGameTitles", C_bool,          "true"),
  O_CHOICE("Show region flags", "Wrapper/ShowRegionFlags", C_bool,         "true"),
  O_CHOICE("Show custom settings badges", "Wrapper/ShowCustomSettingsBadges", C_bool, "true"),
  O_CHOICE("UI animations",     "Wrapper/UiAnimations",   C_bool,          "true"),
  O_CHOICE("Sound effects",     "Wrapper/UiSounds",       C_bool,          "true"),
  O_CHOICE("Check updates at boot", "Wrapper/CheckUpdatesAtBoot", C_bool,   "true"),
};
struct Screen { const char *title; const Opt *opts; int n; bool binds; };
static const Screen g_screens[SCR_COUNT] = {
  { "Graphics",            S_graphics,   (int)(sizeof(S_graphics)/sizeof(Opt)),   false },
  { "3D / Compatibility",  S_enhance,    (int)(sizeof(S_enhance)/sizeof(Opt)),    false },
  { "Frame Generation",    S_framegen,   (int)(sizeof(S_framegen)/sizeof(Opt)),   false },
  { "Audio",               S_audio,      (int)(sizeof(S_audio)/sizeof(Opt)),      false },
  { "Emulation / System",  S_emu,        (int)(sizeof(S_emu)/sizeof(Opt)),        false },
  { "Frame Rate Control",  S_framerate,  (int)(sizeof(S_framerate)/sizeof(Opt)),  false },
  { "Gameplay / Features", S_gameplay,   (int)(sizeof(S_gameplay)/sizeof(Opt)),   false },
  { "Controller",          S_controller, (int)(sizeof(S_controller)/sizeof(Opt)), true  },
  { "Nintendo DS Firmware",S_firmware,   (int)(sizeof(S_firmware)/sizeof(Opt)),   false },
};

struct SettingHelpEntry {
  const char *key;
  const char *kind;
  const char *text;
};

/* DraStic-owned descriptions are condensed from the manual bundled with the
 * Android application. Wrapper-only settings are documented here alongside
 * them so every launcher option has one contextual source of truth. */
static const SettingHelpEntry SETTING_HELP[] = {
  {"Wrapper/Renderer", "Display backend",
   "Deko3D displays core framebuffers directly. Deko3D and Vulkan support LSFG. OpenGL uses NVC0; Zink runs OpenGL on NVK. Restart the game to change backend."},
  {"Wrapper/LowLatency", "Latency / performance",
   "Reduces queued display frames on Deko3D and Vulkan. Enabled by default. Disable if heavy filters cause uneven pacing. Vulkan LSFG requires a deeper queue. Restart the game to apply."},
  {"Wrapper/Layout", "Screen layout",
   "Arranges the two Nintendo DS screens. Hybrid modes enlarge one screen, single-screen modes hide the other, and Custom uses positions saved by either layout editor."},
  {"Wrapper/CustomLayoutEditor", "Screen layout",
   "Opens a preview editor for global or per-game custom screen positions. Saving selects the Custom layout."},
  {"Wrapper/CustomAspectLock", "Screen layout",
   "Keeps each Nintendo DS screen at its native 4:3 shape, or 3:4 when rotated, while resizing a custom layout."},
  {"Wrapper/SwapScreens", "Screen layout",
   "Exchanges the displayed positions of the top and touch screens. Touch input continues to follow the emulated touch screen."},
  {"Wrapper/Rotation", "Screen layout",
   "Rotates gameplay and the in-game interface for book or tate play. Menu navigation directions remain tied to the physical controller."},
  {"Wrapper/ScreenGap", "Screen layout",
   "Adds space between the two emulated screens before the layout is fitted to the display. Larger gaps leave less room for the game image."},
  {"Wrapper/IntegerScale", "Image scaling",
   "Uses whole-number scaling for sharper, evenly sized pixels. Depending on the layout, this can leave unused borders and prevent the image from filling the display."},
  {"Wrapper/VideoFilter", "Post-processing",
   "Applies a GPU scaling filter after DraStic renders the screens. Filters may sharpen, smooth, or stylize the image; Custom uses the shader selected below."},
  {"Wrapper/CustomShader", "Post-processing",
   "Selects a DraStic .dfx custom shader and enables the Custom filter. Vulkan needs a compiled .dfx.nxvk pack; Deko3D needs a .dfx.nxdk pack. Bundled shaders include both."},
  {"Wrapper/Background", "Gameplay artwork",
   "Selects an adaptive DS bezel or an image behind gameplay. Import PNG, JPEG, WebP or BMP from SD, USB or SMB, or copy images to /switch/drastic/backgrounds/. Game screens stay unobstructed in every layout. Supports per-game overrides."},
  {"Wrapper/BackgroundFit", "Gameplay artwork",
   "Contain preserves the whole image with empty borders; Fill crops it to cover the display; Stretch fills without preserving its shape. Artwork follows gameplay rotation. Adaptive bezels fit the screen layout automatically."},
  {"Drastic/ShowFPS", "Performance display",
   "Shows DraStic's on-screen speed and frame-rate indicator while a game is running."},

  {"Wrapper/Gpu3DScale", "Visual enhancement",
   "Draws the 3D graphics with the GPU at a multiple of the Nintendo DS resolution, with every renderer. In most games it is also lighter on the CPU. 2D graphics keep their resolution. Turn it off if the 3D of a game looks wrong."},
  {"Drastic/Threaded3D", "Performance / compatibility",
   "Offloads 3D screen-update work to another CPU thread. It can improve performance, but DraStic warns that some games may show graphical glitches, swapped screens, or instability; disable it when troubleshooting."},
  {"Drastic/DisableEdgeMarking", "Compatibility / visual trade-off",
   "Disables the Nintendo DS edge-marking effect used to draw outlines around some 3D polygons. This can avoid edge-related glitches, but removes an intended visual effect."},
  {"Drastic/Use16BitColor", "Performance / visual trade-off",
   "Uses a lower-precision 16-bit texture format. It may improve performance or reduce memory use, but lowers image quality and can introduce color banding."},
  {"Drastic/Blend", "Compatibility / visual trade-off",
   "Blends consecutive emulated frames. This can reproduce effects that rely on rapid flicker, but may soften motion or create visible ghosting."},
  {"Drastic/FixMainEngineScreen", "Game-specific workaround",
   "Forces the main 2D+3D display engine onto the emulated top screen instead of honoring a game's engine swaps. It helps some games such as the Sonic titles, but can put content on the wrong screen in others."},

  {"Wrapper/LSFGEnabled", "Frame generation",
   "Enables LSFG frame generation (Adaptive or Fixed 2x-4x) with Deko3D or Vulkan. Requires Lossless.dll and activation before launch. It does not increase emulation speed and can add artifacts or latency."},
  {"Wrapper/LSFGMode", "Frame generation",
   "Adaptive dynamically adjusts generated frames up to the display refresh rate and skips interpolation at native rate. Fixed applies a constant 2x-4x multiplier."},
  {"Wrapper/LSFGMultiplier", "Frame generation",
   "Total output frame multiplier used in Fixed mode (2x, 3x, or 4x). Higher multipliers generate more intermediate frames and require more GPU time."},
  {"Wrapper/LSFGTargetFps", "Frame generation",
   "Target output frame rate used in Adaptive mode. Auto follows the 60 Hz Switch display."},
  {"Wrapper/LSFGFlowScale", "Frame generation quality",
   "Sets the resolution used for optical-flow analysis. Half can improve motion detail but costs more GPU time and memory; Quarter is recommended on Switch."},
  {"Wrapper/LSFGPerformance", "Frame generation performance",
   "Uses LSFG's lighter performance-oriented processing path. Disable it only when you prefer image quality and have enough GPU headroom."},
  {"Wrapper/MakoScaler", "Spatial upscaler",
   "Applies open-source MAKO sharpened cubic reconstruction with anti-ringing and local sharpening on Deko3D and Vulkan. Works independently of Lossless.dll."},
  {"Wrapper/MakoScalerSharpness", "Spatial upscaler",
   "Controls the local sharpening strength applied by the MAKO Scaler (0 disables sharpening; default 50)."},
  {"Wrapper/MakoSMAA", "Post-process anti-aliasing",
   "Applies open-source SMAA 1x (HIGH) morphological anti-aliasing on Deko3D and Vulkan. Works independently of Lossless.dll."},

  {"Drastic/SoundEnabled", "Audio",
   "Enables or mutes emulated Nintendo DS sound."},
  {"Wrapper/Volume", "Audio",
   "Sets the final Switch output volume without changing the emulated game's own mixer settings."},
  {"Drastic/AudioLatency", "Audio latency / stability",
   "Controls DraStic's audio buffering. Lower settings react sooner but are more likely to crackle or stutter; higher settings are safer when a game cannot maintain steady speed."},
  {"Drastic/MicEnabled", "Nintendo DS microphone",
   "Enables the emulated DS microphone input path. Its source can be simulated noise or a compatible microphone connected to the Switch."},
  {"Wrapper/MicrophoneSource", "Nintendo DS microphone",
   "Simulated noise uses the configured microphone hotkey for games that expect blowing. External microphone captures real audio from a CTIA headset microphone or compatible USB input; Bluetooth microphone input is not supported by Switch."},
  {"Drastic/MicLevel", "Nintendo DS microphone",
   "Sets the microphone strength supplied to the game for both simulated and external input."},
  {"Wrapper/HotkeyMicrophone", "Nintendo DS microphone",
   "Feeds simulated white noise while held. This binding is intentionally inactive when External microphone is selected, because DraStic then receives the captured waveform directly."},

  {"Drastic/CpuThreads", "CPU performance",
   "Sets the number of host worker threads DraStic may use. Switch applications have three usable CPU cores, so 3 is recommended; reduce it only for troubleshooting."},
  {"Drastic/PreloadRoms", "Loading / memory",
   "Loads an uncompressed ROM into memory before play for fast, consistent access. Disabling it lowers memory use but can increase storage access during emulation."},
  {"Drastic/AutoTrim", "Compatibility / memory",
   "Uses only the ROM length declared in its Nintendo DS header. This can reduce memory use for oversized dumps, but should stay off for patched or malformed ROMs unless needed."},
  {"Drastic/IgnoreGamecardLimit", "Game-specific workaround",
   "Ignores the normal Nintendo DS cartridge-size limit. Enable it only when an oversized patched ROM refuses to load."},
  {"Drastic/RtcSystemTime", "Nintendo DS clock",
   "Continuously synchronizes the Nintendo DS clock to the Switch clock. Enabling a custom clock turns this off so time follows emulation speed and savestates instead."},
  {"Drastic/CustomClockEnable", "Nintendo DS clock",
   "Starts the game from the custom date and time below. From then on the clock follows emulation speed and savestates. It takes effect after restarting the game."},
  {"Drastic/CustomClock", "Nintendo DS clock",
   "Sets the local date and time supplied to DraStic when the game starts. This is useful for time-based events in games such as Pokemon and Animal Crossing."},
  {"Drastic/AutosaveInterval", "Save protection",
   "Controls how often DraStic commits automatic in-game save data while running. Shorter intervals reduce the amount of progress at risk after a crash, but write to storage more often."},
  {"Wrapper/StateSlot", "Savestates",
   "Selects the savestate slot used by the quick save and quick load hotkeys. Slots range from 0 to 9."},

  {"Drastic/LuaEnabled", "Gameplay feature",
   "Allows DraStic Lua scripts to run for supported games. Disable it if you do not use scripts or when troubleshooting script-related behavior."},
  {"Drastic/Slot2Type", "Nintendo DS accessory",
   "Chooses the accessory emulated in the Nintendo DS Slot-2 port. GBA Cart loads matching .gba/.sav files for supported game bonuses; the other modes emulate SRAM, rumble, or motion accessories."},
  {"Drastic/BackupInSavestates", "Save compatibility",
   "Stores a copy of the in-game save inside each savestate so both remain synchronized. DraStic recommends keeping this enabled because mismatched saves can cause corruption, especially in Pokemon games."},
  {"Drastic/RawSaveFormat", "Save-file compatibility",
   "Writes in-game backup memory as a raw save file for easier interchange with other emulators and tools. Leave it off when you need DraStic's normal save format."},

  {"Wrapper/Vibration", "Slot-2 Rumble Pak",
   "Forwards an emulated Slot-2 Rumble Pak effect to Switch controller vibration. It only has an effect when a game and the selected Slot-2 accessory use rumble."},
  {"Wrapper/Motion", "Motion input",
   "Forwards Joy-Con gyro and accelerometer data to DraStic's motion input. It is mainly useful with a compatible Slot-2 motion accessory or motion-aware homebrew."},
  {"Wrapper/AnalogDpad", "Controller input",
   "Lets the left analog stick act as the Nintendo DS D-Pad in addition to the physical D-Pad."},
  {"Wrapper/RightStickButtons", "Controller input",
   "Lets the right stick press the Nintendo DS buttons by their place: X up, A right, B down and Y left. Between two of them it presses both. The normal buttons keep working, and the stick no longer moves the stylus."},
  {"Wrapper/AnalogDeadzone", "Controller input",
   "Sets how far a stick must move before it presses a DS direction or button. Raise it to prevent drift; lower it for faster response."},
  {"Wrapper/StylusMode", "Touch input",
   "Off disables the controller cursor. Right stick moves a relative cursor, while Motion controls map the calibrated controller angle to an absolute point on the DS touch screen. The right stick doesn't move the cursor while it is used as A/B/X/Y or a hotkey uses one of its directions alone."},
  {"Wrapper/AnalogTouchButton", "Touch input",
   "Chooses the controller button that presses the virtual stylus at its current stick or motion-controlled cursor position."},
  {"Wrapper/AnalogStylusSpeed", "Touch input",
   "Controls how quickly the right-stick stylus cursor moves across the DS touch screen."},
  {"Wrapper/MotionStylusSensitivity", "Touch input",
   "Controls how far the motion stylus travels for a given controller tilt. Recenter after changing how you hold the Switch, Joy-Con, or Pro Controller."},
  {"Wrapper/HotkeyMotionStylusRecenter", "Touch input",
   "Calibrates the current controller angle as the center of the DS touch screen. It is consumed by the wrapper while motion stylus mode is active."},
  {"Wrapper/MouseStylus", "Touch input",
   "Lets a connected USB mouse point at the displayed DS touch screen. The left mouse button presses the stylus, and screen rotation is applied automatically."},
  {"Wrapper/FastForwardMode", "Hotkey behavior",
   "Hold runs fast-forward only while its hotkey is held. Toggle keeps fast-forward active until the hotkey is pressed again."},

  {"Drastic/FrameskipValue", "Performance / visual trade-off",
   "Sets how many frames the selected frame-skip method may omit. Zero disables skipping. Higher values can improve speed but make motion choppy and may visually break some games."},
  {"Drastic/FrameskipType", "Performance / visual trade-off",
   "Chooses when frames are omitted. Automatic skips when emulation falls behind; Fixed uses the configured ratio, while Aggressive and Maximum favor speed more strongly over smoothness and compatibility."},
  {"Drastic/FrameskipSafe", "Compatibility / performance",
   "Uses DraStic's more conservative frame-skipping behavior to reduce visual problems in sensitive games. It may provide less speedup than normal skipping."},
  {"Drastic/FastForwardSpeed", "Speed control",
   "Caps the speed used while fast-forward is active. 50% acts as slow motion; Unlimited runs only as fast as the Switch and current game allow."},
  {"Drastic/AutoFireSpeed", "Controller input",
   "Sets how rapidly supported DS buttons repeat while the auto-fire modifier hotkey is active."},

  {"Drastic/FirmwareNickname", "Firmware profile",
   "Sets the nickname stored in the emulated Nintendo DS firmware profile. Games may display this name."},
  {"Drastic/FirmwareLanguage", "Firmware profile",
   "Sets the language reported by the emulated DS firmware. Auto follows the Switch system language and falls back to English when that language is not supported by Nintendo DS."},
  {"Drastic/FirmwareColor", "Firmware profile",
   "Sets the favorite color stored in the emulated Nintendo DS user profile using the original 16-color Nintendo DS palette. Some games use it for personalization."},
  {"Drastic/FirmwareBirthdayMonth", "Firmware profile",
   "Sets the birthday month stored in the emulated Nintendo DS user profile."},
  {"Drastic/FirmwareBirthdayDay", "Firmware profile",
   "Sets the birthday day stored in the emulated Nintendo DS user profile."},

  {"Wrapper/LauncherRotation", "Launcher orientation",
   "Rotates the complete SDL launcher by 0, 90, 180, or 270 degrees. The 90 and 270 degree modes use the portrait layout. Touch follows the displayed interface, while D-Pad and stick navigation keep their normal physical directions."},
  {"Wrapper/StartPage", "Library layout",
   "Chooses the tab the launcher opens on. The game you played last is selected."},
  {"Wrapper/GridColumns", "Library layout",
   "Sets how many game covers are displayed across each library row. More columns make each cover smaller."},
  {"Wrapper/GridRows", "Library layout",
   "Sets how many rows of game covers are shown on each library page. More rows make each cover smaller."},
  {"Wrapper/ShowGameTitles", "Library layout",
   "Shows or hides game names below their covers in the library."},
  {"Wrapper/ShowRegionFlags", "Library layout",
   "Shows or hides the region flag in the top-left corner of each game cover."},
  {"Wrapper/ShowCustomSettingsBadges", "Library layout",
   "Shows or hides the settings icon on games that have per-game settings. The settings themselves are not changed."},
  {"Wrapper/UiAnimations", "Launcher appearance",
   "Enables launcher transitions, moving highlights, carousel motion, and artwork crossfades."},
  {"Wrapper/UiSounds", "Launcher audio",
   "Enables navigation, confirmation, and back sound effects in the SDL launcher."},
  {"Wrapper/CheckUpdatesAtBoot", "Launcher updates",
   "Checks GitHub for a newer DrasticDS_nx release when the launcher starts. The check is skipped for HOME Menu game shortcuts."},
  {"Wrapper/Pad/A", "Controller mapping", "Maps the Nintendo DS A button to a Switch controller button."},
  {"Wrapper/Pad/B", "Controller mapping", "Maps the Nintendo DS B button to a Switch controller button."},
  {"Wrapper/Pad/X", "Controller mapping", "Maps the Nintendo DS X button to a Switch controller button."},
  {"Wrapper/Pad/Y", "Controller mapping", "Maps the Nintendo DS Y button to a Switch controller button."},
  {"Wrapper/Pad/L", "Controller mapping", "Maps the Nintendo DS L shoulder button to a Switch controller button."},
  {"Wrapper/Pad/R", "Controller mapping", "Maps the Nintendo DS R shoulder button to a Switch controller button."},
  {"Wrapper/Pad/Start", "Controller mapping", "Maps the Nintendo DS Start button to a Switch controller button."},
  {"Wrapper/Pad/Select", "Controller mapping", "Maps the Nintendo DS Select button to a Switch controller button."},
  {"Wrapper/Pad/Up", "Controller mapping", "Maps Nintendo DS D-Pad Up to a Switch controller button."},
  {"Wrapper/Pad/Down", "Controller mapping", "Maps Nintendo DS D-Pad Down to a Switch controller button."},
  {"Wrapper/Pad/Left", "Controller mapping", "Maps Nintendo DS D-Pad Left to a Switch controller button."},
  {"Wrapper/Pad/Right", "Controller mapping", "Maps Nintendo DS D-Pad Right to a Switch controller button."},
  {"Wrapper/HotkeyMenu", "Hotkey binding", "Opens DraStic's in-game menu with the selected Switch button combination."},
  {"Wrapper/HotkeyFastForward", "Hotkey binding", "Holds or toggles fast-forward using the behavior selected by Fast-forward mode."},
  {"Wrapper/HotkeySwapScreens", "Hotkey binding", "Swaps the Nintendo DS top and bottom screens during gameplay."},
  {"Wrapper/HotkeyAutoFire", "Hotkey binding", "Uses the selected button combination as the auto-fire modifier."},
  {"Wrapper/HotkeyLid", "Hotkey binding", "Closes or opens the emulated Nintendo DS lid."},
  {"Wrapper/HotkeySaveState", "Hotkey binding", "Saves a state to the currently selected savestate slot."},
  {"Wrapper/HotkeyLoadState", "Hotkey binding", "Loads a state from the currently selected savestate slot."},
  {"Wrapper/HotkeyNextSlot", "Hotkey binding", "Selects the next savestate slot."},
  {"Wrapper/HotkeyPreviousSlot", "Hotkey binding", "Selects the previous savestate slot."},
  {"Wrapper/HotkeyReset", "Hotkey binding", "Resets the running Nintendo DS game."},
  {"Wrapper/HotkeyQuit", "Hotkey binding", "Stops emulation and returns to the DraStic launcher."},
  {"Wrapper/Language", "Launcher language", "Chooses the language used by the SDL launcher. System follows the Switch console language."},
};

struct SettingHelpInfo {
  const char *kind;
  std::string text;
};

static SettingHelpInfo settingHelpFor(const Opt &option) {
  if(option.key){
    for(const SettingHelpEntry &entry:SETTING_HELP)
      if(!strcmp(entry.key,option.key)) return {entry.kind,entry.text};
  }
  if(option.type==OT_SUBMENU){
    if(option.sub==SCR_ENHANCE)
      return {"Settings group","Contains DraStic 3D enhancements, performance trade-offs, and game-specific visual compatibility workarounds."};
    if(option.sub==SCR_FIRMWARE)
      return {"Settings group","Edits the nickname, language, favorite color, and birthday reported by the emulated Nintendo DS firmware."};
    if(option.sub==SCR_FRAMERATE)
      return {"Settings group","Contains frame skipping, fast-forward speed, and auto-fire timing. Frame skipping trades visual accuracy and smoothness for performance."};
  }
  if(option.type==OT_STATUS)
    return {"Required component","Shows whether the Lossless Scaling frame-generation library is installed. LSFG settings remain unavailable when this component is missing."};
  return {"Setting help unavailable","This setting is missing its required exact help entry."};
}

static void commitAll() {
  for (int s = 0; s < SCR_COUNT; s++)
    for (int i = 0; i < g_screens[s].n; i++) {
      const Opt &o = g_screens[s].opts[i];
      if (o.key && (o.type == OT_CHOICE || o.type == OT_RANGE ||
                    o.type == OT_TEXT || o.type == OT_HOTKEY ||
                    o.type == OT_SHADER || o.type == OT_BACKGROUND || o.type == OT_DATETIME)) {
        std::string v = iniGet(o.key, o.def);
        iniSet(o.key, v.c_str());
      }
    }
}

static SDL_Window   *g_win = nullptr;
static SDL_Renderer *g_ren = nullptr;
// The system font, opened at the sizes the pages use.
static PlFontData g_fontData{};
static std::map<int, TTF_Font*> g_fonts;
static PlSharedFontType g_uiFontType = PlSharedFontType_Total;
static SDL_Texture  *g_logo = nullptr;
static int SW = 1280, SH = 720;
static int g_outputW = 1280, g_outputH = 720;
// Layout is always expressed in a fixed 1280x720 logical space; SDL scales it
// up to the real output.  g_fontScale is the scale the currently loaded fonts
// were opened at, which can lag g_uiScale until reloadUiFonts() runs again.
static float g_uiScale = 1.0f;
static float g_fontScale = 1.0f;
static bool g_presentVsync = false;
static int g_launcherRotation = 0;
static bool g_launcherPortrait = false;
static SDL_Texture *g_uiTarget = nullptr;
static bool g_romfsReady = false;
static bool g_sdlReady = false;
static bool g_ttfReady = false;
static bool g_imgReady = false;
static bool g_plReady = false;
static bool g_griddbReady = false;
static bool g_storageSocketReady = false;
static std::string g_launcherNroPath;
static std::string g_updateNoticeTag;
static std::string g_updateNotifiedTag;
static Uint32 g_updateNoticeUntil = 0;
static Uint32 g_fxT = 0;
static Uint32 g_interactionAnimationUntil=0;
static std::array<bool,2> g_libraryTriggers{};
static std::string g_toastMessage;
static Uint32 g_toastUntil = 0;
static void drawPendingToast();

static bool configureLauncherOrientation(int rotation) {
  if(!g_ren || g_outputW<1 || g_outputH<1) return false;
  if(rotation<0||rotation>3) rotation=0;
  const bool portrait=(rotation&1)!=0;
  const int targetWidth=portrait?g_outputH:g_outputW;
  const int targetHeight=portrait?g_outputW:g_outputH;
  SDL_Texture *target=nullptr;
  if(rotation){
    int width=0,height=0;
    if(g_uiTarget) SDL_QueryTexture(g_uiTarget,nullptr,nullptr,&width,&height);
    target=width==targetWidth&&height==targetHeight?g_uiTarget:
      SDL_CreateTexture(g_ren,SDL_PIXELFORMAT_RGBA8888,SDL_TEXTUREACCESS_TARGET,
                        targetWidth,targetHeight);
    if(!target) return false;
    SDL_SetTextureBlendMode(target,SDL_BLENDMODE_NONE);
  }
  if(SDL_SetRenderTarget(g_ren,target)!=0){
    if(target&&target!=g_uiTarget) SDL_DestroyTexture(target);
    return false;
  }
  if(g_uiTarget&&g_uiTarget!=target) SDL_DestroyTexture(g_uiTarget);
  g_uiTarget=target;
  g_launcherRotation=rotation;
  g_launcherPortrait=portrait;
  SW=portrait?720:1280;
  SH=portrait?1280:720;
  g_uiScale=std::min(g_outputW/1280.0f,g_outputH/720.0f);
  SDL_RenderSetViewport(g_ren,nullptr);
  SDL_RenderSetScale(g_ren,g_uiScale,g_uiScale);
  ui::SetOutput((float)SW,(float)SH,g_uiScale);
  return true;
}

static void presentUi() {
  drawPendingToast();
  if(!g_uiTarget){
    SDL_RenderPresent(g_ren);
    return;
  }
  SDL_RenderSetClipRect(g_ren,nullptr);
  SDL_SetRenderTarget(g_ren,nullptr);
  SDL_RenderSetScale(g_ren,1.0f,1.0f);
  SDL_SetRenderDrawColor(g_ren,0,0,0,255);
  SDL_RenderClear(g_ren);
  /* Odd quarter-turns use a portrait render target. RenderCopyEx rotates its
     destination around the centre, so its pre-rotation rectangle swaps the
     physical dimensions and is centred beyond the output bounds. */
  SDL_Rect destination = (g_launcherRotation&1)
      ? SDL_Rect{(g_outputW-g_outputH)/2,(g_outputH-g_outputW)/2,
                 g_outputH,g_outputW}
      : SDL_Rect{0,0,g_outputW,g_outputH};
  SDL_RenderCopyEx(g_ren,g_uiTarget,nullptr,&destination,
                   g_launcherRotation*90.0,nullptr,
                   SDL_FLIP_NONE);
  SDL_RenderPresent(g_ren);
  SDL_SetRenderTarget(g_ren,g_uiTarget);
  SDL_RenderSetScale(g_ren,g_uiScale,g_uiScale);
}

static bool g_uiAnimations = true;
static bool g_showGameTitles = true;
static bool g_showRegionFlags = true;
static bool g_showCustomSettingsBadges = true;
static int g_gridColumns = 6;
static int g_gridRows = 2;
// What a tap on a button hint presses. Every frame starts without any.
static std::vector<std::pair<SDL_FRect,int>> g_footHits;

static constexpr SDL_Color COL_BG = { 8, 12, 24, 255 };

static void fillRect(int x,int y,int w,int h, SDL_Color c){ ui::Fill({(float)x,(float)y,(float)w,(float)h},c); }

// Layout uses 720p coordinates; text textures retain the output resolution.
static int fontMetric(int pixels){ return (int)std::ceil(pixels/g_fontScale); }
struct TextKey {
  TTF_Font *font;
  Uint32 color;
  std::string text;
  bool operator==(const TextKey &other) const {
    return font == other.font && color == other.color && text == other.text;
  }
};

struct TextKeyHash {
  size_t operator()(const TextKey &key) const {
    size_t hash = std::hash<std::string>{}(key.text);
    hash ^= std::hash<TTF_Font *>{}(key.font) + 0x9e3779b9 + (hash << 6) + (hash >> 2);
    hash ^= std::hash<Uint32>{}(key.color) + 0x9e3779b9 + (hash << 6) + (hash >> 2);
    return hash;
  }
};

struct TextEntry {
  SDL_Texture *texture;
  float width;
  float height;
  size_t bytes;
  Uint64 use;
};

struct MetricKey {
  TTF_Font *font;
  std::string text;
  bool operator==(const MetricKey &other) const { return font == other.font && text == other.text; }
};

struct MetricKeyHash {
  size_t operator()(const MetricKey &key) const {
    size_t hash = std::hash<std::string>{}(key.text);
    return hash ^ (std::hash<TTF_Font *>{}(key.font) + 0x9e3779b9 + (hash << 6) + (hash >> 2));
  }
};

struct MetricEntry { int width; Uint64 use; };

static std::unordered_map<TextKey, TextEntry, TextKeyHash> g_textCache;
static std::unordered_map<MetricKey, MetricEntry, MetricKeyHash> g_metricCache;
static size_t g_textCacheBytes = 0;
static Uint64 g_textUseSerial = 0;
static constexpr size_t TEXT_CACHE_LIMIT = 512;
static constexpr size_t TEXT_CACHE_BYTES = 12 * 1024 * 1024;
static constexpr size_t METRIC_CACHE_LIMIT = 2048;

static Uint32 packColor(SDL_Color color) {
  return (Uint32)color.r | ((Uint32)color.g << 8) | ((Uint32)color.b << 16) | ((Uint32)color.a << 24);
}

static void rememberTextMetric(TTF_Font *font, const std::string &text, int width) {
  MetricKey key{font, text};
  auto found = g_metricCache.find(key);
  if (found != g_metricCache.end()) {
    found->second.width = width;
    found->second.use = ++g_textUseSerial;
    return;
  }
  if (g_metricCache.size() >= METRIC_CACHE_LIMIT) {
    auto victim = g_metricCache.begin();
    for (auto it = std::next(g_metricCache.begin()); it != g_metricCache.end(); ++it)
      if (it->second.use < victim->second.use) victim = it;
    g_metricCache.erase(victim);
  }
  g_metricCache.emplace(std::move(key), MetricEntry{width, ++g_textUseSerial});
}

static void evictTextEntries(size_t incomingBytes) {
  while (!g_textCache.empty() &&
         (g_textCache.size() >= TEXT_CACHE_LIMIT || g_textCacheBytes > TEXT_CACHE_BYTES - incomingBytes)) {
    auto victim = g_textCache.begin();
    for (auto it = std::next(g_textCache.begin()); it != g_textCache.end(); ++it)
      if (it->second.use < victim->second.use) victim = it;
    SDL_DestroyTexture(victim->second.texture);
    g_textCacheBytes -= victim->second.bytes;
    g_textCache.erase(victim);
  }
}

static void clearTextCaches() {
  for (auto &entry : g_textCache) SDL_DestroyTexture(entry.second.texture);
  g_textCache.clear();
  g_metricCache.clear();
  g_textCacheBytes = 0;
  g_textUseSerial = 0;
}

static TTF_Font *fontAt(int size) {
  auto [font,added]=g_fonts.try_emplace(size,nullptr);
  if(added&&g_fontData.address)
    if(SDL_RWops *data=SDL_RWFromConstMem(g_fontData.address,(int)g_fontData.size))
      font->second=TTF_OpenFontRW(data,1,(int)std::lround(size*g_fontScale));
  return font->second;
}

static void closeLauncherFonts() {
  clearTextCaches();
  for(auto &font:g_fonts) if(font.second) TTF_CloseFont(font.second);
  g_fonts.clear();
}

static void applyLauncherAppearance() {
  g_uiAnimations = strcmp(storeGet(g_global, "Wrapper/UiAnimations", "true"), "false") != 0;
  g_showGameTitles = strcmp(storeGet(g_global, "Wrapper/ShowGameTitles", "true"), "false") != 0;
  g_showRegionFlags = strcmp(storeGet(g_global, "Wrapper/ShowRegionFlags", "true"), "false") != 0;
  g_showCustomSettingsBadges =
      strcmp(storeGet(g_global, "Wrapper/ShowCustomSettingsBadges", "true"), "false") != 0;
  g_gridColumns = std::max(3, std::min(8, atoi(storeGet(g_global, "Wrapper/GridColumns", "6"))));
  g_gridRows = std::max(1, std::min(3, atoi(storeGet(g_global, "Wrapper/GridRows", "2"))));
  ui::SetAnimations(g_uiAnimations);
}

static void drawClassicBackground();

static void drawGradient(const SDL_Rect &rect,SDL_Color first,SDL_Color last,bool horizontal=false){
  const float x=(float)rect.x,y=(float)rect.y,w=(float)rect.w,h=(float)rect.h;
  const SDL_Vertex vertices[]={{{x,y},first,{0,0}},{{x+w,y},horizontal?last:first,{0,0}},
    {{x,y+h},horizontal?first:last,{0,0}},{{x+w,y+h},last,{0,0}}};
  const int indices[]={0,1,2,2,1,3};
  SDL_RenderGeometry(g_ren,nullptr,vertices,4,indices,6);
}

static void clearUiBackground() {
  g_footHits.clear();
  SDL_RenderSetClipRect(g_ren,nullptr);
  SDL_SetRenderDrawColor(g_ren,COL_BG.r,COL_BG.g,COL_BG.b,255);
  SDL_RenderClear(g_ren);
  drawClassicBackground();
}

static void drawText(float x,float y,const char*s,int size,SDL_Color c){
  TTF_Font *f=fontAt(size);
  if(!f||!s||!*s) return;
  TextKey key{f,packColor(c),s};
  auto found=g_textCache.find(key);
  if(found!=g_textCache.end()){
    found->second.use=++g_textUseSerial;
    SDL_FRect d={x,y,found->second.width,found->second.height};
    SDL_RenderCopyF(g_ren,found->second.texture,nullptr,&d);
    return;
  }
  SDL_Surface*sf=TTF_RenderUTF8_Blended(f,s,c); if(!sf) return;
  SDL_Texture*t=SDL_CreateTextureFromSurface(g_ren,sf);
  const size_t bytes=(size_t)sf->w*(size_t)sf->h*4;
  const float w=sf->w/g_fontScale,h=sf->h/g_fontScale; SDL_FreeSurface(sf);
  if(!t) return;
  rememberTextMetric(f,s,(int)std::ceil(w));
  if(bytes<=TEXT_CACHE_BYTES){
    evictTextEntries(bytes);
    TextEntry entry{t,w,h,bytes,++g_textUseSerial};
    auto inserted=g_textCache.emplace(std::move(key),entry);
    g_textCacheBytes+=bytes;
    SDL_FRect d={x,y,w,h};
    SDL_RenderCopyF(g_ren,inserted.first->second.texture,nullptr,&d);
  } else {
    SDL_FRect d={x,y,w,h};
    SDL_RenderCopyF(g_ren,t,nullptr,&d); SDL_DestroyTexture(t);
  }
}
static int textWidth(const char*s,int size){
  TTF_Font *f=fontAt(size);
  if(!f||!s||!*s) return 0;
  MetricKey key{f,s}; auto found=g_metricCache.find(key);
  if(found!=g_metricCache.end()){ found->second.use=++g_textUseSerial; return found->second.width; }
  int w=0,h=0; if(TTF_SizeUTF8(f,s,&w,&h)!=0) return 0;
  w=fontMetric(w);
  rememberTextMetric(f,s,w); return w;
}
static int textHeight(int size){ TTF_Font *font=fontAt(size); return font?fontMetric(TTF_FontHeight(font)):0; }

// Short spelling of the catalog lookup, for list labels built at runtime.
static std::string uiText(const char *text){
  return std::string(LauncherLocalization::Translate(text?text:""));
}
static const char *tr(const char *text){ return LauncherLocalization::Translate(text?text:"").data(); }

static void downloadAllCovers();
static void runUpdateScreen();
static std::string installedReleaseTag();
static void pollUpdateNotification();
static void drawUpdateNotification();
static void toast(const char *msg);
static void toastStatic(const char *msg);
static void modalMessage(const char *title, const std::vector<std::string> &lines);
static void modalMessageStatic(const char *title,std::initializer_list<const char*> lines);
// danger is what Yes does, if that can't be undone. It's red, and isn't selected at first.
static bool confirmBox(const char *title, const std::vector<std::string> &lines,const char *danger=nullptr);
static bool confirmBoxStatic(const char *title,std::initializer_list<const char*> lines,const char *danger=nullptr);

// What popups are drawn over: the page that opened them, without its hints.
static std::function<void()> g_page;
struct PageScope {
  explicit PageScope(std::function<void()> draw) : previous(std::exchange(g_page,std::move(draw))) {}
  ~PageScope(){ g_page=std::move(previous); }
  PageScope(const PageScope&)=delete;
  PageScope &operator=(const PageScope&)=delete;
  std::function<void()> previous;
};

// The settings while they're open: their categories, beside the page of the selected one.
struct Rail {
  std::vector<ui::Category> categories;   // with their English names, as the detail
  std::string detail;
  std::function<void(int)> info;
  int selected=0;
  bool focused=true;   // the categories have the cursor, and not the page
  int depth=0;         // how many pages are open in the category
  int jump=-1;         // the category to show next
  bool left=false;     // the settings close
};
static Rail *g_rail=nullptr;
static bool railLeaving(){ return g_rail&&(g_rail->jump>=0||g_rail->left); }
// A page that can be open in the settings.
struct SettingsPage {
  SettingsPage(){ if(g_rail) ++g_rail->depth; }
  ~SettingsPage(){ if(g_rail) --g_rail->depth; }
  SettingsPage(const SettingsPage&)=delete;
  SettingsPage &operator=(const SettingsPage&)=delete;
};

static int dropdown(const SDL_FRect &row,const char *const *labels,int count,int current,
                    bool localizeChoices=false,const SDL_Color *swatches=nullptr);
static void beginScreenFx();
static void drawFadeIn();
static void runBusyTask(const std::string &title,const std::string &detail,
                        const std::function<void()> &task,std::atomic_bool *cancel=nullptr);
static SDL_Texture *loadScaledTexture(const std::string &path,int width,int height,bool preserveAspect=false);
static void pumpCoverDecodeResults();
static void cancelQueuedCoverDecodes();
static bool g_rescanAfterSettings = false;
static SDL_Texture *g_flag[4] = { nullptr, nullptr, nullptr, nullptr };
static void fillCircle(int cx,int cy,int r,SDL_Color c){
  SDL_SetRenderDrawColor(g_ren,c.r,c.g,c.b,c.a);
  for(int dy=-r;dy<=r;dy++){ int dx=(int)(sqrt((double)(r*r-dy*dy))+0.5); SDL_RenderDrawLine(g_ren,cx-dx,cy+dy,cx+dx,cy+dy); }
}
static SDL_Texture *makeFlagTex(int region,int W,int H){
  SDL_Texture *t=SDL_CreateTexture(g_ren,SDL_PIXELFORMAT_RGBA8888,SDL_TEXTUREACCESS_TARGET,W,H);
  if(!t) return nullptr;
  SDL_SetTextureBlendMode(t,SDL_BLENDMODE_BLEND);
  SDL_Texture *previous=SDL_GetRenderTarget(g_ren);
  float scaleX=1.0f,scaleY=1.0f;SDL_RenderGetScale(g_ren,&scaleX,&scaleY);
  SDL_SetRenderTarget(g_ren,t);
  SDL_RenderSetScale(g_ren,1.0f,1.0f);
  SDL_SetRenderDrawColor(g_ren,0,0,0,0); SDL_RenderClear(g_ren);
  if(region==3){
    fillRect(0,0,W,H,(SDL_Color){245,245,245,255});
    fillCircle(W/2,H/2,H*30/100,(SDL_Color){188,0,45,255});
  } else if(region==1){
    for(int i=0;i<7;i++) fillRect(0,i*H/7,W,H/7+1,(i%2)?(SDL_Color){235,235,235,255}:(SDL_Color){178,34,52,255});
    fillRect(0,0,W*2/5,(H*4)/7,(SDL_Color){45,50,110,255});
    for(int ry=0;ry<2;ry++)for(int cc=0;cc<3;cc++) fillRect(5+cc*(W*2/5-8)/3,4+ry*8,2,2,(SDL_Color){255,255,255,255});
  } else if(region==2){
    fillRect(0,0,W,H,(SDL_Color){0,51,153,255});
    for(int i=0;i<12;i++){ double a=i*6.28318/12.0; int sx=W/2+(int)(cos(a)*W*0.30), sy=H/2+(int)(sin(a)*H*0.32);
      fillRect(sx-1,sy-1,2,2,(SDL_Color){255,204,0,255}); }
  }
  SDL_SetRenderTarget(g_ren,previous);
  SDL_RenderSetScale(g_ren,scaleX,scaleY);
  return t;
}
static void makeFlags(){ g_flag[1]=makeFlagTex(1,36,24); g_flag[2]=makeFlagTex(2,36,24); g_flag[3]=makeFlagTex(3,36,24); }

static PlSharedFontType requestedUiFontType(){
  const std::string_view language=LauncherLocalization::CurrentLanguage();
  if(language=="zh-Hans") return PlSharedFontType_ChineseSimplified;
  if(language=="zh-Hant") return PlSharedFontType_ChineseTraditional;
  return PlSharedFontType_Standard;
}
static bool reloadUiFonts(){
  const PlSharedFontType requested=requestedUiFontType();
  // g_fontScale is part of the identity of the loaded faces: after a dock or
  // undock the same font type still has to be reopened at the new scale.
  if(g_uiFontType==requested&&g_fontScale==g_uiScale) return true;
  if(!g_plReady) return false;

  PlFontData fontData{};
  if(R_FAILED(plGetSharedFontByType(&fontData,requested))||
     !fontData.address||!fontData.size||fontData.size>INT_MAX) return false;
  // Fonts are opened at the output resolution so glyphs stay crisp when the
  // 720p layout is scaled up; every metric is converted back with fontMetric().
  closeLauncherFonts();
  g_fontData=fontData;
  g_fontScale=g_uiScale;
  g_uiFontType=requested;
  ui::SetOutput((float)SW,(float)SH,g_uiScale);
  if(fontAt(20)) return true;
  g_uiFontType=PlSharedFontType_Total;
  return false;
}

struct FootItem { const char *button; const char *label; };

// An upright page can need a second line for its hints.
static float footerHeight(){ return ui::FOOTER_HEIGHT+(g_launcherPortrait?32:0); }

// Returns where the hints can start.
static float drawLauncherMark(){
  int w=0,h=0;
  if(!g_logo||SDL_QueryTexture(g_logo,nullptr,nullptr,&w,&h)!=0||h<1) return ui::Margin();
  const SDL_FRect rect{ui::Margin(),SH-72.f,w*50.f/h,50};
  ui::Picture(g_logo,rect,10,true);
  return rect.x+rect.w+24;
}

static void drawFooterHints(const std::vector<FootItem> &items){
  std::vector<ui::Hint> hints;
  for(const FootItem &item:items) hints.push_back({item.button,tr(item.label)});
  const auto boxes=ui::DrawHints(hints,drawLauncherMark(),SH-34.f);
  g_footHits.clear();
  for(size_t index=0;index<items.size();index++){
    const std::string_view button=items[index].button;
    const int pressed=button=="A"?(int)BTN_CONFIRM:button=="B"?(int)BTN_CANCEL:button=="X"?(int)BTN_X:
                      button=="Y"?(int)BTN_Y:button=="+"?(int)SDL_CONTROLLER_BUTTON_START:
                      button=="−"?(int)SDL_CONTROLLER_BUTTON_BACK:button=="R"?(int)SDL_CONTROLLER_BUTTON_RIGHTSHOULDER:-1;
    if(pressed>=0) g_footHits.push_back({boxes[index],pressed});
  }
}

// Tapping a footer hint synthesises the controller button it stands for, so
// every hint on every screen is a touch target without per-screen code.
static bool pressFooterButton(int x,int y){
  for(const auto &[box,button]:g_footHits){
    if(!ui::Contains(box,(float)x,(float)y)) continue;
    SDL_Event press{};press.type=SDL_CONTROLLERBUTTONDOWN;
    press.cbutton.button=(Uint8)button;
    return SDL_PushEvent(&press)==1;
  }
  return false;
}
enum TouchKind { TOUCH_NONE, TOUCH_TAP, TOUCH_SWIPE_L, TOUCH_SWIPE_R, TOUCH_SCROLL_UP, TOUCH_SCROLL_DOWN };
struct TouchG {
  bool active=false, vertical=false;
  SDL_FingerID fid=0;
  float x0=0,y0=0,lastY=0;
  Uint32 t0=0;
};
static TouchG g_touch;
static int g_touchScrollSteps=1;
static void touchUiPoint(float normalizedX,float normalizedY,float &x,float &y){
  switch(g_launcherRotation){
    case 1:
      x=normalizedY*SW;
      y=(1.0f-normalizedX)*SH;
      break;
    case 2:
      x=(1.0f-normalizedX)*SW;
      y=(1.0f-normalizedY)*SH;
      break;
    case 3:
      x=(1.0f-normalizedY)*SW;
      y=normalizedX*SH;
      break;
    default:
      x=normalizedX*SW;
      y=normalizedY*SH;
      break;
  }
}
static TouchKind touchFeed(const SDL_Event &e,int *ox,int *oy){
  const int TAP_MOVE=26, SWIPE_DX=90, SCROLL_STEP=30; const Uint32 TAP_MS=400;
  if(e.type==SDL_FINGERDOWN){
    if(g_touch.active && SDL_GetTicks()-g_touch.t0 < 2000) return TOUCH_NONE;
    g_touch.active=true; g_touch.vertical=false; g_touch.fid=e.tfinger.fingerId;
    touchUiPoint(e.tfinger.x,e.tfinger.y,g_touch.x0,g_touch.y0);
    g_touch.lastY=g_touch.y0; g_touch.t0=SDL_GetTicks();
  } else if(e.type==SDL_FINGERMOTION && g_touch.active && e.tfinger.fingerId==g_touch.fid){
    float ux=0,uy=0; touchUiPoint(e.tfinger.x,e.tfinger.y,ux,uy);
    float dx=ux-g_touch.x0, dy=uy-g_touch.y0;
    if(!g_touch.vertical && fabsf(dy)>TAP_MOVE && fabsf(dy)>fabsf(dx)*1.15f) g_touch.vertical=true;
    if(g_touch.vertical){
      float step=uy-g_touch.lastY;
      if(fabsf(step)>=SCROLL_STEP){
        g_touchScrollSteps=std::min(6,std::max(1,(int)(fabsf(step)/SCROLL_STEP)));
        g_touch.lastY=uy;
        if(ox) *ox=(int)ux;
        if(oy) *oy=(int)uy;
        return step<0?TOUCH_SCROLL_UP:TOUCH_SCROLL_DOWN;
      }
    }
  } else if(e.type==SDL_FINGERUP && g_touch.active && e.tfinger.fingerId==g_touch.fid){
    g_touch.active=false;
    float ux=0,uy=0; touchUiPoint(e.tfinger.x,e.tfinger.y,ux,uy);
    float dx=ux-g_touch.x0, dy=uy-g_touch.y0;
    Uint32 dt=SDL_GetTicks()-g_touch.t0;
    if(ox) *ox=(int)ux;
    if(oy) *oy=(int)uy;
    if(g_touch.vertical || (fabsf(dy)>=55 && fabsf(dy)>fabsf(dx)*1.15f)){
      float remaining=uy-g_touch.lastY;
      if(fabsf(remaining)<18 && g_touch.vertical) return TOUCH_NONE;
      g_touchScrollSteps=std::min(6,std::max(1,(int)(fabsf(g_touch.vertical?remaining:dy)/SCROLL_STEP)));
      return (g_touch.vertical?remaining:dy)<0?TOUCH_SCROLL_UP:TOUCH_SCROLL_DOWN;
    }
    if(fabsf(dx)>=SWIPE_DX && fabsf(dx)>fabsf(dy)*1.5f) return dx<0?TOUCH_SWIPE_L:TOUCH_SWIPE_R;
    if(fabsf(dx)<=TAP_MOVE && fabsf(dy)<=TAP_MOVE && dt<=TAP_MS)
      return pressFooterButton((int)ux,(int)uy)?TOUCH_NONE:TOUCH_TAP;
  }
  return TOUCH_NONE;
}

static bool touchScrollList(TouchKind kind,int &sel,int &top,int count,int visible){
  if((kind!=TOUCH_SCROLL_UP && kind!=TOUCH_SCROLL_DOWN) || count<=0) return false;
  const int previous=sel;
  int delta=(kind==TOUCH_SCROLL_UP?1:-1)*g_touchScrollSteps;
  sel=std::max(0,std::min(count-1,sel+delta));
  if(sel<top) top=sel;
  if(sel>=top+visible) top=sel-visible+1;
  if(top<0) top=0;
  if(sel!=previous) uiAudioPlay(UiSound::Navigate);
  return true;
}

static bool g_stickXLatched=false, g_stickYLatched=false;
static char stickNav(const SDL_Event &e){
  const int TH=18000, DZ=8000;
  if(e.type!=SDL_CONTROLLERAXISMOTION) return 0;
  if(e.caxis.axis==SDL_CONTROLLER_AXIS_LEFTX){
    if(!g_stickXLatched && e.caxis.value<-TH){ g_stickXLatched=true; return 'L'; }
    if(!g_stickXLatched && e.caxis.value> TH){ g_stickXLatched=true; return 'R'; }
    if(e.caxis.value>-DZ && e.caxis.value<DZ) g_stickXLatched=false;
  } else if(e.caxis.axis==SDL_CONTROLLER_AXIS_LEFTY){
    if(!g_stickYLatched && e.caxis.value<-TH){ g_stickYLatched=true; return 'U'; }
    if(!g_stickYLatched && e.caxis.value> TH){ g_stickYLatched=true; return 'D'; }
    if(e.caxis.value>-DZ && e.caxis.value<DZ) g_stickYLatched=false;
  }
  return 0;
}
static void pumpStick(const SDL_Event &e){
  char n=stickNav(e); if(!n) return;
  SDL_Event s; memset(&s,0,sizeof(s));
  s.type=SDL_CONTROLLERBUTTONDOWN;
  s.cbutton.button = n=='U'?SDL_CONTROLLER_BUTTON_DPAD_UP : n=='D'?SDL_CONTROLLER_BUTTON_DPAD_DOWN
                   : n=='L'?SDL_CONTROLLER_BUTTON_DPAD_LEFT : SDL_CONTROLLER_BUTTON_DPAD_RIGHT;
  SDL_PushEvent(&s);
}

static SDL_GameController *g_pad=nullptr;
static bool g_exitRequested=false;
static int g_navHeld=0;
static Uint32 g_navSince=0,g_navLast=0;
static Uint32 g_lastUiActivity=0;
// Events taken off SDL's queue by the frame wait are held here instead of
// being pushed back: re-queuing appends them behind whatever SDL has since
// added, so a press could be reordered or delayed past the frame that was
// waiting for it.  pollUiEvent() drains this first, in arrival order.
static std::deque<SDL_Event> g_waitedEvents;

static void openController(int index) {
  if (!g_pad && index >= 0 && SDL_IsGameController(index))
    g_pad = SDL_GameControllerOpen(index);
}

static void closeController() {
  g_libraryTriggers={};
  if (!g_pad) return;
  SDL_GameControllerClose(g_pad);
  g_pad = nullptr;
  g_stickXLatched = g_stickYLatched = false;
  g_navHeld = 0;
  g_navSince = g_navLast = 0;
}

// Docking or undocking swaps the renderer output between 1280x720 and
// 1920x1080 while the launcher is open.  Without this the logical space, the
// render scale and the font scale all stay at their startup values and the
// whole UI is mis-scaled until the launcher is restarted.
static void handleOutputSizeChange() {
  if(!g_ren||!g_win) return;
  int width=0,height=0;
  // Cheap first pass: the window is the thing that actually changes size, and
  // querying it touches no renderer state.
  SDL_GetWindowSize(g_win,&width,&height);
  if(width<1||height<1||(width==g_outputW&&height==g_outputH)) return;
  // SDL_GetRendererOutputSize reports the *bound render target's* size, so the
  // rotation target has to be detached for the authoritative answer.
  SDL_Texture *previous=SDL_GetRenderTarget(g_ren);
  if(previous) SDL_SetRenderTarget(g_ren,nullptr);
  const int queried=SDL_GetRendererOutputSize(g_ren,&width,&height);
  if(previous) SDL_SetRenderTarget(g_ren,previous);
  if(queried!=0||width<1||height<1) return;
  if(width==g_outputW&&height==g_outputH) return;
  g_outputW=width; g_outputH=height;
  if(!configureLauncherOrientation(g_launcherRotation)) return;
  // reloadUiFonts() reopens the faces at the new g_uiScale; it is a no-op when
  // the scale has not actually moved.
  if(g_fontScale!=g_uiScale) (void)reloadUiFonts();
  clearTextCaches();
  g_footHits.clear();
  g_touch={};
}

static bool beginUiFrame() {
  if (g_exitRequested) return false;
  if (!appletMainLoop()) {
    g_exitRequested = true;
    return false;
  }
  if(g_pad&&!SDL_GameControllerGetAttached(g_pad)) closeController();
  // Cheap query; catches a dock/undock even when SDL emits no window event.
  handleOutputSizeChange();
  // Texture creation belongs to the SDL thread.  Image decoding/scaling is
  // performed by the cover worker and only completed pixel buffers arrive
  // here, capped to a small upload budget per frame.
  pumpCoverDecodeResults();
  ui::BeginFrame();
  return true;
}

// Block when the UI is idle, but keep a 60 Hz cadence for active transitions.
// Worker wake events make scans, USB hotplug and downloads immediately visible.
static void waitForNextUiFrame(bool animated=true, Uint32 requestedDeadline=0) {
  if(g_exitRequested||SDL_HasEvents(SDL_FIRSTEVENT,SDL_LASTEVENT))return;
  for(;;){
    const Uint32 now=SDL_GetTicks();
    const bool transitionActive=(animated&&g_uiAnimations&&now-g_fxT<180)||ui::Moving();
    const bool recentInput=now-g_lastUiActivity<240;
    const bool animate=transitionActive||recentInput||g_navHeld||g_touch.active||
                       (g_uiAnimations&&!SDL_TICKS_PASSED(now,g_interactionAnimationUntil));
    // A vsynced present already blocked for the frame; sleeping on top of it
    // would halve the marquee/transition cadence.
    if(animate&&g_presentVsync) return;
    Uint32 deadline=requestedDeadline;
    auto includeDeadline=[&](Uint32 candidate){
      if(candidate&&!SDL_TICKS_PASSED(now,candidate)&&
         (!deadline||SDL_TICKS_PASSED(deadline,candidate))) deadline=candidate;
    };
    includeDeadline(g_toastUntil);
    includeDeadline(g_updateNoticeUntil);
    if(g_navHeld) includeDeadline(g_navLast+85);
    int timeout=animate?16:250;
    if(deadline){
      const Uint32 remaining=deadline-now;
      timeout=std::min(timeout,(int)std::min<Uint32>(remaining,250));
    }
    SDL_Event event{};
    if(SDL_WaitEventTimeout(&event,std::max(1,timeout))){
      g_waitedEvents.push_back(event); return;
    }
    const Uint32 after=SDL_GetTicks();
    if(animate||
       (requestedDeadline&&SDL_TICKS_PASSED(after,requestedDeadline))||
       (g_toastUntil&&SDL_TICKS_PASSED(after,g_toastUntil))||
       (g_updateNoticeUntil&&SDL_TICKS_PASSED(after,g_updateNoticeUntil))||
       (g_navHeld&&SDL_TICKS_PASSED(after,g_navLast+85))) return;
    // Static screens stay asleep, but periodically service the HOME/lifecycle
    // state so app shutdown never waits on an unbounded SDL event wait.
    if(!appletMainLoop()){
      g_exitRequested=true;
      SDL_Event quit{};quit.type=SDL_QUIT;SDL_PushEvent(&quit);
      return;
    }
  }
}

static int keyboardNavigationButton(SDL_Keycode key) {
  switch(key){
    case SDLK_RETURN: case SDLK_KP_ENTER: return BTN_CONFIRM;
    case SDLK_ESCAPE: return BTN_CANCEL;
    case SDLK_UP: return SDL_CONTROLLER_BUTTON_DPAD_UP;
    case SDLK_DOWN: return SDL_CONTROLLER_BUTTON_DPAD_DOWN;
    case SDLK_LEFT: return SDL_CONTROLLER_BUTTON_DPAD_LEFT;
    case SDLK_RIGHT: return SDL_CONTROLLER_BUTTON_DPAD_RIGHT;
    case SDLK_PAGEUP: return SDL_CONTROLLER_BUTTON_LEFTSHOULDER;
    case SDLK_PAGEDOWN: return SDL_CONTROLLER_BUTTON_RIGHTSHOULDER;
    case SDLK_s: return SDL_CONTROLLER_BUTTON_X;
    case SDLK_F1: return BTN_X;
    case SDLK_SPACE: return SDL_CONTROLLER_BUTTON_START;
    default: return -1;
  }
}

static bool pollUiEvent(SDL_Event &event) {
  for (;;) {
    if(!g_waitedEvents.empty()){
      event=g_waitedEvents.front();
      g_waitedEvents.pop_front();
    } else if(!SDL_PollEvent(&event)) return false;
    g_lastUiActivity=SDL_GetTicks();
    if (event.type == SDL_QUIT) {
      g_exitRequested = true;
      continue;
    }
    if (event.type == SDL_WINDOWEVENT &&
        (event.window.event == SDL_WINDOWEVENT_SIZE_CHANGED ||
         event.window.event == SDL_WINDOWEVENT_RESIZED)) {
      handleOutputSizeChange();
      continue;
    }
    if (event.type == SDL_CONTROLLERDEVICEADDED) {
      openController(event.cdevice.which);
      continue;
    }
    if (event.type == SDL_CONTROLLERDEVICEREMOVED) {
      if (g_pad) {
        SDL_Joystick *joystick = SDL_GameControllerGetJoystick(g_pad);
        if (joystick && SDL_JoystickInstanceID(joystick) == event.cdevice.which)
          closeController();
      }
      continue;
    }
    if(event.type==SDL_KEYDOWN){
      int button=keyboardNavigationButton(event.key.keysym.sym);
      if(button>=0){
        SDL_Event press{};
        press.type=SDL_CONTROLLERBUTTONDOWN;
        press.cbutton.button=(Uint8)button;
        SDL_PushEvent(&press);
      }
    }
    if (event.type == SDL_CONTROLLERBUTTONDOWN) {
      switch (event.cbutton.button) {
        case BTN_CONFIRM: uiAudioPlay(UiSound::Confirm); break;
        case BTN_CANCEL: uiAudioPlay(UiSound::Back); break;
        case SDL_CONTROLLER_BUTTON_DPAD_UP:
        case SDL_CONTROLLER_BUTTON_DPAD_DOWN:
        case SDL_CONTROLLER_BUTTON_DPAD_LEFT:
        case SDL_CONTROLLER_BUTTON_DPAD_RIGHT:
        case SDL_CONTROLLER_BUTTON_LEFTSHOULDER:
        case SDL_CONTROLLER_BUTTON_RIGHTSHOULDER:
          uiAudioPlay(UiSound::Navigate); break;
        default: break;
      }
    }
    return true;
  }
}

static void navRepeat(){
  if(!g_pad||!SDL_GameControllerGetAttached(g_pad)) return;
  const int TH=18000;
  int dir=0;
  if(SDL_GameControllerGetButton(g_pad,SDL_CONTROLLER_BUTTON_DPAD_UP)   || SDL_GameControllerGetAxis(g_pad,SDL_CONTROLLER_AXIS_LEFTY)<-TH) dir=SDL_CONTROLLER_BUTTON_DPAD_UP;
  else if(SDL_GameControllerGetButton(g_pad,SDL_CONTROLLER_BUTTON_DPAD_DOWN) || SDL_GameControllerGetAxis(g_pad,SDL_CONTROLLER_AXIS_LEFTY)> TH) dir=SDL_CONTROLLER_BUTTON_DPAD_DOWN;
  else if(SDL_GameControllerGetButton(g_pad,SDL_CONTROLLER_BUTTON_DPAD_LEFT)  || SDL_GameControllerGetAxis(g_pad,SDL_CONTROLLER_AXIS_LEFTX)<-TH) dir=SDL_CONTROLLER_BUTTON_DPAD_LEFT;
  else if(SDL_GameControllerGetButton(g_pad,SDL_CONTROLLER_BUTTON_DPAD_RIGHT) || SDL_GameControllerGetAxis(g_pad,SDL_CONTROLLER_AXIS_LEFTX)> TH) dir=SDL_CONTROLLER_BUTTON_DPAD_RIGHT;
  Uint32 now=SDL_GetTicks();
  if(dir!=g_navHeld){ g_navHeld=dir; g_navSince=now; g_navLast=now; return; }
  if(!dir) return;
  const Uint32 DELAY=360, RATE=85;
  if(now-g_navSince<DELAY || now-g_navLast<RATE) return;
  g_navLast=now;
  SDL_Event s; memset(&s,0,sizeof(s)); s.type=SDL_CONTROLLERBUTTONDOWN; s.cbutton.button=(Uint8)dir;
  SDL_PushEvent(&s);
}

struct Game {
  std::string path;
  std::string file;
  std::string title;
  std::string headerTitle;
  std::string gameCode;
  std::string key;
  std::string baseIdentity;
  std::string canonicalPath;
  // Stable physical volume identity captured when the file was scanned.  Do
  // not infer ownership from a mutable umsN: alias after a hotplug event.
  std::string sourceStableId;
  // The previous path-derived key and oldest filename-derived key are retained
  // only for one-way migration and old forwarder compatibility.
  std::string pathKey;
  std::string legacyKey;
  uint64_t fingerprint = 0;
  long long fileSize = 0;
  long long modified = 0;
  SDL_Texture *cover = nullptr;
  bool coverIsRomIcon = false;
  bool hasCover = false;
  Uint32 coverAt = 0;
  Uint64 coverUse = 0;
  Uint64 coverRequest = 0;
  bool triedCover = false;
  SDL_Texture *background=nullptr;
  Uint64 backgroundUse=0,backgroundRequest=0;
  bool backgroundQueued=false,triedBackground=false;
  bool coverQueued = false;
  bool hasCfg = false;
  bool legacyUnique = false;
  bool allowLegacyMigration = true;
  int region = 0;
  long long played = 0;
};
static std::vector<Game> g_games;
static void releaseGameArtwork(Game &game){
  if(game.cover) SDL_DestroyTexture(game.cover);
  if(game.background) SDL_DestroyTexture(game.background);
  game.cover=game.background=nullptr;
}

struct LibraryIdentityRecord{
  std::string id,fingerprint,baseIdentity,canonicalPath,currentPath;
  std::vector<std::string> previousPaths;
  bool retired=false;
};
static std::vector<LibraryIdentityRecord> g_libraryIdentities;
static std::unordered_set<std::string> g_claimedLibraryIds,g_reservedLibraryIds;
static bool g_libraryIdentitiesDirty=false;
static constexpr size_t MAX_PREVIOUS_LIBRARY_PATHS=4;
static std::string foldedKey(std::string key);
enum class LibraryView { Recent, All, Favorites };
static LibraryView g_libraryView=LibraryView::Recent;
static bool g_settingsFocused=false;
static std::array<float,3> g_libraryTabOpen{1,0,0};
static Uint32 g_libraryAnimationTick=0;
static std::array<std::string,3> g_librarySelections;
static constexpr size_t BACKGROUND_CACHE_LIMIT=4;
static std::string g_backgroundTarget,g_backgroundCurrent,g_backgroundPrevious;
static Uint32 g_backgroundSince=0;

static std::unordered_set<std::string> g_favorites;
static std::vector<Game*> g_visibleGames;
static Uint64 g_coverUseSerial = 0;
// Two maximum-size 8x3 pages fit without evicting the page being viewed.
// Each decoded cover is capped at 360x540 RGBA (under 0.75 MiB).
static constexpr size_t COVER_CACHE_LIMIT = 64;

static Store g_recent;
static const char *RECENT_INI = "sdmc:/switch/drastic/recent.ini";

static int detectRegion(const std::string &code, const std::string &file) {
  if (code.size() == 4) {
    switch ((char)toupper((unsigned char)code[3])) {
      case 'J': return 3;
      case 'E': case 'N': return 1;
      case 'P': case 'D': case 'F': case 'H': case 'I': case 'S':
      case 'U': case 'V': case 'X': case 'Y': case 'Z': return 2;
      default: break;
    }
  }
  std::string tags="|"; int depth = 0;
  for (char c : file) {
    if (c=='('||c=='[') depth++;
    else if (c==')'||c==']') { if (depth) depth--; if (depth==0) tags += '|'; }
    else if (depth) tags += (char)tolower((unsigned char)c);
  }
  auto has = [&](const char *s){ return tags.find(s) != std::string::npos; };
  if (has("japan")||has("ntsc-j")||has("jpn")||has("|j|")) return 3;
  if (has("usa")||has("ntsc-u")||has("america")||has("|u|")) return 1;
  if (has("europe")||has("pal")||has("australia")||has("|uk|")||has("france")||
      has("germany")||has("spain")||has("ital")||has("|e|")) return 2;
  std::string l; for (char c : file) l += (char)tolower((unsigned char)c);
  if (l.find("ntsc-j")!=std::string::npos) return 3;
  if (l.find("ntsc-u")!=std::string::npos) return 1;
  return 0;
}
// A game without a cover has the icon of its file, on a wide card.
static bool usesWideCard(const Game &game) {
  const char *extension=strrchr(game.file.c_str(),'.');
  return !game.hasCover&&extension&&!strcasecmp(extension,".nds");
}
static void rebuildLibraryView() {
  g_visibleGames.clear();
  for(Game &game:g_games){
    if(g_libraryView==LibraryView::Recent&&game.played<=0) continue;
    if(g_libraryView==LibraryView::Favorites&&!g_favorites.count(game.key)) continue;
    g_visibleGames.push_back(&game);
  }
  if(g_libraryView==LibraryView::Recent){
    std::stable_sort(g_visibleGames.begin(),g_visibleGames.end(),[](const Game *a,const Game *b){
      return a->played>b->played;
    });
    return;
  }
  // Covers and wide cards are on pages of their own. The larger group comes first.
  const size_t wide=std::count_if(g_visibleGames.begin(),g_visibleGames.end(),[](const Game *game){ return usesWideCard(*game); });
  const bool wideFirst=wide*2>g_visibleGames.size();
  std::stable_partition(g_visibleGames.begin(),g_visibleGames.end(),[&](const Game *game){ return usesWideCard(*game)==wideFirst; });
}
static void loadLibraryOrganization(){
  g_favorites.clear();
  const int count=std::clamp(atoi(storeGet(g_global,"Library/FavoriteCount","0")),0,65536);
  for(int index=0;index<count;index++){
    const char *id=storeGet(g_global,("Library/Favorite"+std::to_string(index)).c_str(),"");
    if(*id) g_favorites.insert(id);
  }
  const char *start=storeGet(g_global,"Wrapper/StartPage","recent");
  g_libraryView=!strcmp(start,"all")?LibraryView::All:!strcmp(start,"favorites")?LibraryView::Favorites:LibraryView::Recent;
  g_libraryTabOpen={0,0,0};
  g_libraryTabOpen[(int)g_libraryView]=1;
}
static void saveLibraryOrganization(){
  storeRemovePrefix(g_global,"Library/Favorite");
  storeSet(g_global,"Library/FavoriteCount",std::to_string(g_favorites.size()).c_str());
  size_t index=0;
  for(const auto &id:g_favorites)
    storeSet(g_global,("Library/Favorite"+std::to_string(index++)).c_str(),id.c_str());
  storeSave(g_global,LAUNCHER_INI);
}
static Game *visibleGame(int index){
  return index>=0&&index<(int)g_visibleGames.size()?g_visibleGames[index]:nullptr;
}
// Where the cursor starts: on the game played last.
static int lastPlayedIndex(){
  int best=0;
  for(int index=1;index<(int)g_visibleGames.size();index++)
    if(g_visibleGames[index]->played>g_visibleGames[best]->played) best=index;
  return best;
}
static int visibleIndexForKey(const std::string &key){
  for(int i=0;i<(int)g_visibleGames.size();i++) if(g_visibleGames[i]->key==key) return i;
  return 0;
}
static int libraryTabCount(){ return 3; }

static int libraryTabIndex(){ return (int)g_libraryView; }

static void selectLibraryTab(int tab,int &selection){
  if(Game *game=visibleGame(selection)) g_librarySelections[libraryTabIndex()]=game->key;
  tab=std::clamp(tab,0,libraryTabCount()-1);
  g_libraryView=(LibraryView)tab;
  rebuildLibraryView();
  selection=visibleIndexForKey(g_librarySelections[tab]);
  beginScreenFx();
}

static void applySort() {
  std::stable_sort(g_games.begin(),g_games.end(),[](const Game &a,const Game &b){
    return strcasecmp(a.title.c_str(),b.title.c_str())<0;
  });
  rebuildLibraryView();
}
static void recordPlayed(const Game &game){
  long long seq = atoll(storeGet(g_global,"Wrapper/PlaySeq","0")) + 1;
  char b[24]; snprintf(b,sizeof(b),"%lld",seq);
  storeSet(g_global,"Wrapper/PlaySeq",b);
  storeSet(g_recent,game.key.c_str(),b);
  if (!game.pathKey.empty()) storeRemove(g_recent,game.pathKey.c_str());
  if (game.legacyUnique && !game.legacyKey.empty())
    storeRemove(g_recent, game.legacyKey.c_str());
}

static bool hasGameExtension(const char *n) {
  const char *e = strrchr(n, '.');
  if (!e) return false;
  static const char *x[] = { ".nds", ".zip", ".rar" };
  for (auto s : x) if (!strcasecmp(e, s)) return true;
  return false;
}
static std::string toEmu(const std::string &path) {
  return path.rfind("sdmc:", 0) == 0 ? path.substr(5) : path;
}
static bool launcherOnlyWrapperKey(const std::string &key) {
  if(key.rfind("Wrapper/GamePath",0)==0) return true;
  static const char *keys[]={
    "Wrapper/GameDir","Wrapper/SteamGridDBKey","Wrapper/UiSounds",
    "Wrapper/Theme","Wrapper/Language","Wrapper/LauncherRotation",
    "Wrapper/GridColumns","Wrapper/GridRows","Wrapper/ShowGameTitles",
    "Wrapper/ShowRegionFlags","Wrapper/ShowCustomSettingsBadges",
    "Wrapper/UiAnimations","Wrapper/CheckUpdatesAtBoot","Wrapper/StartPage",
    "Wrapper/InstalledReleaseTag","Wrapper/SortMode","Wrapper/PlaySeq"
  };
  return std::any_of(std::begin(keys),std::end(keys),[&](const char *candidate){return key==candidate;});
}
static bool runtimeOwnedKey(const std::string &key) {
  return key=="Wrapper/CoreSo"||key=="Wrapper/LauncherPath"||
         key=="Wrapper/GameKey"||key=="Wrapper/GameConfigPath"||
         key=="Wrapper/BackgroundCache"||
         key=="Wrapper/CpuBoost"||key=="Drastic/RomPath";
}
static bool runtimeConfigKey(const std::string &key) {
  if(key.rfind("Drastic/",0)==0) return true;
  if(key.rfind("Storage/Smb",0)==0) return true;
  return key.rfind("Wrapper/",0)==0&&!launcherOnlyWrapperKey(key);
}
static Store makeRuntimeConfig(const Store &global,const std::string &romPath) {
  Store runtime;
  // Required launch paths stay first even if a future runtime file grows.
  storeSet(runtime,"Wrapper/CoreSo",CORE_SO_PATH);
  storeSet(runtime,"Drastic/RomPath",romPath.c_str());
  for(const auto &entry:global.kv)
    if(runtimeConfigKey(entry.k)&&!runtimeOwnedKey(entry.k))
      storeSet(runtime,entry.k.c_str(),entry.v.c_str());
  return runtime;
}
static std::string join(const std::string &b, const std::string &n) { std::string r=b; if(!r.empty()&&r.back()=='/') r.pop_back(); return r+"/"+n; }
static std::string foldedKey(std::string key);
static bool pathAtOrBelow(const std::string &path,const std::string &root);

static std::string normalizeLocationPath(const std::string &input) {
  std::string path=trim(input);
  if(path.empty()) return {};
  std::string output;
  output.reserve(path.size()+1);
  bool slash=false;
  for(char c:path){
    if(c=='\\') c='/';
    if(c=='/'){
      if(slash) continue;
      slash=true;
    } else slash=false;
    output+=c;
  }
  size_t colon=output.find(':');
  if(colon!=std::string::npos && colon+1==output.size()) output+='/';
  size_t minimum=colon==std::string::npos?1:colon+2;
  while(output.size()>minimum && output.back()=='/') output.pop_back();
  return output;
}

static std::string pathIdentity(const std::string &input) {
  return foldedKey(normalizeLocationPath(input));
}

static constexpr const char *UNAVAILABLE_USB_PREFIX="unavailable_usb:/";

static bool decodeUnavailableUsbSource(const std::string &source,std::string *stableId,
                                       std::string *relative) {
  if(source.rfind(UNAVAILABLE_USB_PREFIX,0)!=0)return false;
  const size_t start=strlen(UNAVAILABLE_USB_PREFIX),slash=source.find('/',start);
  const std::string id=source.substr(start,slash==std::string::npos?std::string::npos:slash-start);
  if(id.empty()||id.find(':')!=std::string::npos)return false;
  if(stableId)*stableId=id;
  if(relative)*relative=slash==std::string::npos?std::string{}:source.substr(slash);
  return true;
}

static std::string unavailableUsbSource(const std::string &stableId,const std::string &relative) {
  std::string result=std::string(UNAVAILABLE_USB_PREFIX)+stableId;
  if(!relative.empty()&&relative.front()!='/')result+='/';
  result+=relative;
  return normalizeLocationPath(result);
}

static std::vector<std::string> loadGameSources() {
  std::vector<std::string> paths;
  if(storeHas(g_global,"Wrapper/GamePathCount")){
    int count=std::max(0,std::min(16,atoi(storeGet(g_global,"Wrapper/GamePathCount","0"))));
    for(int i=0;i<count;i++){
      std::string key="Wrapper/GamePath"+std::to_string(i);
      std::string path=normalizeLocationPath(storeGet(g_global,key.c_str(),""));
      const std::string stableId=storeGet(g_global,("Wrapper/GamePathStable"+std::to_string(i)).c_str(),"");
      if(!stableId.empty()){
        const std::string root=SwitchStorage::ResolveUsbPath(stableId);
        if(!root.empty()) path=normalizeLocationPath(root+storeGet(g_global,("Wrapper/GamePathRelative"+std::to_string(i)).c_str(),""));
        else path=unavailableUsbSource(stableId,storeGet(g_global,("Wrapper/GamePathRelative"+std::to_string(i)).c_str(),""));
      }
      if(!path.empty()) paths.push_back(std::move(path));
    }
  } else {
    std::string legacy=normalizeLocationPath(storeGet(g_global,"Wrapper/GameDir",DEF_GAMEDIR));
    if(!legacy.empty()) paths.push_back(std::move(legacy));
  }
  std::unordered_set<std::string> seen;
  paths.erase(std::remove_if(paths.begin(),paths.end(),[&](const std::string &path){
    return !seen.insert(pathIdentity(path)).second;
  }),paths.end());
  return paths;
}

static void saveGameSources(const std::vector<std::string> &input) {
  struct PersistedBinding{std::string id,relative,path;};
  std::vector<PersistedBinding> persisted;
  const int oldCount=std::max(0,std::min(16,atoi(storeGet(g_global,"Wrapper/GamePathCount","0"))));
  persisted.reserve(oldCount);
  for(int i=0;i<oldCount;i++){
    PersistedBinding binding;
    binding.path=normalizeLocationPath(storeGet(g_global,("Wrapper/GamePath"+std::to_string(i)).c_str(),""));
    binding.id=storeGet(g_global,("Wrapper/GamePathStable"+std::to_string(i)).c_str(),"");
    binding.relative=storeGet(g_global,("Wrapper/GamePathRelative"+std::to_string(i)).c_str(),"");
    if(!binding.id.empty())persisted.emplace_back(std::move(binding));
  }
  std::vector<std::string> paths;
  std::unordered_set<std::string> seen;
  for(const auto &entry:input){
    std::string path=normalizeLocationPath(entry);
    if(!path.empty() && seen.insert(pathIdentity(path)).second && paths.size()<16) paths.push_back(std::move(path));
  }
  struct Binding{std::string id,relative;};
  std::vector<Binding> bindings(paths.size());
  const auto usbLocations=SwitchStorage::ListUsbLocations();
  for(size_t i=0;i<paths.size();i++){
    if(decodeUnavailableUsbSource(paths[i],&bindings[i].id,&bindings[i].relative))continue;
    for(const auto &location:usbLocations){
      const std::string root=normalizeLocationPath(location.path);
      if(pathAtOrBelow(paths[i],root)){
        bindings[i].id=location.id;
        bindings[i].relative=paths[i].substr(root.size());
        break;
      }
    }
    if(!bindings[i].id.empty())continue;
    // Saving while USB is still initializing must not erase a known stable
    // binding. Match the exact previously resolved path only; never transfer
    // a binding between arbitrary paths merely because an alias is similar.
    for(const auto &old:persisted)if(pathIdentity(old.path)==pathIdentity(paths[i])){
      bindings[i].id=old.id;bindings[i].relative=old.relative;break;
    }
  }
  storeRemovePrefix(g_global,"Wrapper/GamePath");
  storeSet(g_global,"Wrapper/GamePathCount",std::to_string(paths.size()).c_str());
  for(size_t i=0;i<paths.size();i++){
    std::string key="Wrapper/GamePath"+std::to_string(i);
    storeSet(g_global,key.c_str(),paths[i].c_str());
    if(!bindings[i].id.empty()){
      storeSet(g_global,("Wrapper/GamePathStable"+std::to_string(i)).c_str(),bindings[i].id.c_str());
      storeSet(g_global,("Wrapper/GamePathRelative"+std::to_string(i)).c_str(),bindings[i].relative.c_str());
    }
  }
  storeRemove(g_global,"Wrapper/GameDir");
}

static std::vector<std::string> loadFavoriteFolders() {
  std::vector<std::string> paths;
  int count=std::max(0,std::min(24,atoi(storeGet(g_global,"Browser/FavoriteCount","0"))));
  std::unordered_set<std::string> seen;
  for(int i=0;i<count;i++){
    std::string key="Browser/Favorite"+std::to_string(i);
    std::string path=normalizeLocationPath(storeGet(g_global,key.c_str(),""));
    if(!path.empty() && seen.insert(pathIdentity(path)).second) paths.push_back(std::move(path));
  }
  return paths;
}

static void saveFavoriteFolders(const std::vector<std::string> &input) {
  std::vector<std::string> paths;
  std::unordered_set<std::string> seen;
  for(const auto &entry:input){
    std::string path=normalizeLocationPath(entry);
    if(!path.empty()&&seen.insert(pathIdentity(path)).second&&paths.size()<24) paths.push_back(std::move(path));
  }
  storeRemovePrefix(g_global,"Browser/Favorite");
  storeSet(g_global,"Browser/FavoriteCount",std::to_string(paths.size()).c_str());
  for(size_t i=0;i<paths.size();i++){
    std::string key="Browser/Favorite"+std::to_string(i);
    storeSet(g_global,key.c_str(),paths[i].c_str());
  }
  storeSave(g_global,LAUNCHER_INI);
}

static std::vector<SwitchStorage::SmbShare> loadSmbSharesFromStore() {
  std::vector<SwitchStorage::SmbShare> shares;
  std::unordered_set<std::string> ids;
  int count=std::max(0,std::min(8,atoi(storeGet(g_global,"Storage/SmbCount","0"))));
  for(int i=0;i<count;i++){
    std::string prefix="Storage/Smb"+std::to_string(i);
    SwitchStorage::SmbShare share;
    share.id=storeGet(g_global,(prefix+"Id").c_str(),"");
    share.name=storeGet(g_global,(prefix+"Name").c_str(),"");
    share.server=storeGet(g_global,(prefix+"Server").c_str(),"");
    share.share=storeGet(g_global,(prefix+"Share").c_str(),"");
    share.path=storeGet(g_global,(prefix+"Path").c_str(),"");
    share.user=storeGet(g_global,(prefix+"User").c_str(),"");
    share.password=storeGet(g_global,(prefix+"Password").c_str(),"");
    share.domain=storeGet(g_global,(prefix+"Domain").c_str(),"");
    const char *automatic=storeGet(g_global,(prefix+"AutoMount").c_str(),"true");
    share.autoMount=!strcmp(automatic,"true")||!strcmp(automatic,"1");
    if(!SwitchStorage::SmbRootPath(share.id).empty()&&!share.server.empty()&&!share.share.empty()&&ids.insert(share.id).second)
      shares.push_back(std::move(share));
  }
  return shares;
}

static void saveSmbShares(const std::vector<SwitchStorage::SmbShare> &shares) {
  storeRemovePrefix(g_global,"Storage/Smb");
  storeSet(g_global,"Storage/SmbCount",std::to_string(shares.size()).c_str());
  for(size_t i=0;i<shares.size();i++){
    const auto &share=shares[i]; std::string prefix="Storage/Smb"+std::to_string(i);
    storeSet(g_global,(prefix+"Id").c_str(),share.id.c_str());
    storeSet(g_global,(prefix+"Name").c_str(),share.name.c_str());
    storeSet(g_global,(prefix+"Server").c_str(),share.server.c_str());
    storeSet(g_global,(prefix+"Share").c_str(),share.share.c_str());
    storeSet(g_global,(prefix+"Path").c_str(),share.path.c_str());
    storeSet(g_global,(prefix+"User").c_str(),share.user.c_str());
    storeSet(g_global,(prefix+"Password").c_str(),share.password.c_str());
    storeSet(g_global,(prefix+"Domain").c_str(),share.domain.c_str());
    storeSet(g_global,(prefix+"AutoMount").c_str(),share.autoMount?"true":"false");
  }
  storeSave(g_global,LAUNCHER_INI);
}

static bool isJunkToken(const std::string &tok) {
  std::string l;
  for (char c : tok) l += (char)tolower((unsigned char)c);
  static const char *junk[] = {
    "pal","ntsc","ntsc-u","ntsc-j","ntscu","ntscj","usa","us","europe","eu","japan","jp","jpn",
    "world","korea","asia","multi","multi3","multi5","proper","unl","demo","beta","prototype","enfrespt",
  };
  for (auto j : junk) if (l == j) return true;
  if (l.size() >= 2 && l[0] == 'v' && isdigit((unsigned char)l[1])) return true;
  return false;
}
static std::string cleanTitle(const std::string &file) {
  std::string s = file;
  size_t dot = s.find_last_of('.');
  if (dot != std::string::npos) s = s.substr(0, dot);
  std::string o; int depth = 0;
  for (char c : s) {
    if (c == '(' || c == '[' || c == '{') depth++;
    else if (c == ')' || c == ']' || c == '}') { if (depth) depth--; }
    else if (!depth) o += (c == '_') ? ' ' : c;
  }
  std::string w; bool sp = true;
  for (char c : o) { if (isspace((unsigned char)c)) { if (!sp) w += ' '; sp = true; } else { w += c; sp = false; } }
  o = trim(w);
  std::string filtered;
  for(size_t start=0;start<o.size();){
    size_t end=o.find(' ',start);
    std::string token=o.substr(start,end==std::string::npos?std::string::npos:end-start);
    if(foldedKey(token)!="enfrespt"){
      if(!filtered.empty()) filtered+=' ';
      filtered+=token;
    }
    if(end==std::string::npos) break;
    start=end+1;
  }
  o=std::move(filtered);
  for (;;) {
    size_t p = o.find_last_of(" -");
    std::string last = (p == std::string::npos) ? o : o.substr(p + 1);
    if (!last.empty() && isJunkToken(last) && p != std::string::npos) {
      o = trim(o.substr(0, p));
      while (!o.empty() && (o.back() == '-' || o.back() == ' ' || o.back() == '.')) o.pop_back();
    } else break;
  }
  return trim(o);
}
static std::string sanitize(const std::string &file) {
  std::string s = file;
  size_t dot = s.find_last_of('.');
  if (dot != std::string::npos) s = s.substr(0, dot);
  std::string o;
  for (char c : s) o += (isalnum((unsigned char)c) || c=='-'||c=='_') ? c : '_';
  return o;
}

static std::string foldedKey(std::string key) {
  std::transform(key.begin(), key.end(), key.begin(), [](unsigned char c) { return (char)std::tolower(c); });
  return key;
}

static bool readNdsMetadata(const std::string &path, std::string &title,
                            std::string &code) {
  const char *extension = strrchr(path.c_str(), '.');
  if (!extension || strcasecmp(extension, ".nds")) return false;
  unsigned char header[16] = {};
  FILE *file = fopen(path.c_str(), "rb");
  if (!file) return false;
  const bool ok = fread(header, 1, sizeof(header), file) == sizeof(header);
  fclose(file);
  if (!ok) return false;

  title.clear();
  for (int index = 0; index < 12 && header[index]; index++) {
    const unsigned char character = header[index];
    title += (character >= 32 && character < 127) ? (char)character : ' ';
  }
  title = trim(title);
  while (!title.empty() && title.back() == ' ') title.pop_back();

  code.clear();
  for (int index = 12; index < 16; index++) {
    const unsigned char character = header[index];
    if (!isalnum(character)) { code.clear(); break; }
    code += (char)toupper(character);
  }
  return !title.empty() || code.size() == 4;
}

static std::string makeGameKey(const std::string &file, const std::string &path,
                               const std::string &code) {
  std::string base = code.size() == 4 ? sanitize(code) : sanitize(file);
  if (base.empty()) base = "game";
  if (base.size() > 80) base.resize(80);

  uint64_t hash = 1469598103934665603ULL;
  for (unsigned char c : pathIdentity(path)) {
    hash ^= c;
    hash *= 1099511628211ULL;
  }
  char suffix[24];
  snprintf(suffix, sizeof(suffix), "-%016llx", (unsigned long long)hash);
  return base + suffix;
}

static uint64_t fingerprintGameFile(const std::string &path, const struct stat &st) {
  uint64_t hash=1469598103934665603ULL;
  auto feed=[&](const void *data,size_t size){
    const auto *bytes=static_cast<const unsigned char*>(data);
    for(size_t i=0;i<size;i++){ hash^=bytes[i]; hash*=1099511628211ULL; }
  };
  const uint64_t size=static_cast<uint64_t>(st.st_size);
  feed(&size,sizeof(size));
  FILE *file=fopen(path.c_str(),"rb");
  if(!file) return hash;
  std::array<unsigned char,65536> buffer{};
  size_t read=fread(buffer.data(),1,buffer.size(),file);
  feed(buffer.data(),read);
  if(st.st_size>static_cast<off_t>(buffer.size())&&
     fseeko(file,st.st_size-static_cast<off_t>(buffer.size()),SEEK_SET)==0){
    read=fread(buffer.data(),1,buffer.size(),file);
    feed(buffer.data(),read);
  }
  fclose(file);
  return hash;
}

static std::string hexFingerprint(uint64_t fingerprint){char value[24]{};snprintf(value,sizeof(value),"%016llx",(unsigned long long)fingerprint);return value;}
static std::string stableGameKey(const std::string &code,uint64_t fingerprint);

static std::string canonicalGamePath(const std::string &input){
  const std::string path=normalizeLocationPath(input);
  for(const auto &location:SwitchStorage::ListUsbLocations()){
    const std::string root=normalizeLocationPath(location.path);
    if(!pathAtOrBelow(path,root))continue;
    std::string relative=path.substr(std::min(path.size(),root.size()));while(!relative.empty()&&relative.front()=='/')relative.erase(relative.begin());
    return "usb:"+foldedKey(location.id)+"/"+foldedKey(relative);
  }
  for(const auto &share:SwitchStorage::LoadSmbShares(LAUNCHER_INI)){
    const std::string root=normalizeLocationPath(SwitchStorage::SmbRootPath(share.id));
    if(root.empty()||!pathAtOrBelow(path,root))continue;
    std::string relative=path.substr(std::min(path.size(),root.size()));while(!relative.empty()&&relative.front()=='/')relative.erase(relative.begin());
    return "smb:"+foldedKey(share.id)+"/"+foldedKey(relative);
  }
  return pathIdentity(path);
}

static std::string identityScope(const std::string &canonical){
  if(canonical.rfind("usb:",0)==0||canonical.rfind("smb:",0)==0){const size_t slash=canonical.find('/',4);return canonical.substr(0,slash);}
  const size_t colon=canonical.find(':');return colon==std::string::npos?std::string{}:canonical.substr(0,colon+1);
}

static void rememberPreviousPath(LibraryIdentityRecord &record,const std::string &path){
  const std::string normalized=normalizeLocationPath(path);if(normalized.empty())return;
  record.previousPaths.erase(std::remove_if(record.previousPaths.begin(),record.previousPaths.end(),[&](const std::string &entry){return pathIdentity(entry)==pathIdentity(normalized);}),record.previousPaths.end());
  record.previousPaths.push_back(normalized);if(record.previousPaths.size()>MAX_PREVIOUS_LIBRARY_PATHS)record.previousPaths.erase(record.previousPaths.begin(),record.previousPaths.end()-MAX_PREVIOUS_LIBRARY_PATHS);
}

static bool loadLibraryIdentities(){
  g_libraryIdentities.clear();std::unordered_set<std::string> ids;
  const bool migrateFromGlobal=!storeHas(g_metadata,"Library/IdentityCount")&&
                               storeHas(g_global,"Library/IdentityCount");
  Store &identityStore=migrateFromGlobal?g_global:g_metadata;
  const int count=std::clamp(atoi(storeGet(identityStore,"Library/IdentityCount","0")),0,16384);
  for(int index=0;index<count;index++){
    const std::string prefix="Library/Identity"+std::to_string(index);LibraryIdentityRecord record;
    record.id=storeGet(identityStore,(prefix+"Id").c_str(),"");record.fingerprint=storeGet(identityStore,(prefix+"Fingerprint").c_str(),"");record.baseIdentity=storeGet(identityStore,(prefix+"BaseIdentity").c_str(),"");record.canonicalPath=storeGet(identityStore,(prefix+"Path").c_str(),"");record.currentPath=storeGet(identityStore,(prefix+"CurrentPath").c_str(),"");record.retired=!strcmp(storeGet(identityStore,(prefix+"Retired").c_str(),"false"),"true");
    const int previous=std::clamp(atoi(storeGet(identityStore,(prefix+"PreviousPathCount").c_str(),"0")),0,(int)MAX_PREVIOUS_LIBRARY_PATHS);
    for(int item=0;item<previous;item++){std::string path=normalizeLocationPath(storeGet(identityStore,(prefix+"PreviousPath"+std::to_string(item)).c_str(),""));if(!path.empty())record.previousPaths.push_back(std::move(path));}
    const bool valid=!record.id.empty()&&record.id.size()<=96&&std::all_of(record.id.begin(),record.id.end(),[](unsigned char c){return std::isalnum(c)||c=='-'||c=='_';});
    if(valid&&!record.fingerprint.empty()&&ids.insert(record.id).second)g_libraryIdentities.push_back(std::move(record));
  }
  return migrateFromGlobal;
}

static void saveLibraryIdentities(){
  storeRemovePrefix(g_global,"Library/Identity");
  storeRemovePrefix(g_metadata,"Library/Identity");storeSet(g_metadata,"Library/IdentityCount",std::to_string(g_libraryIdentities.size()).c_str());
  for(size_t index=0;index<g_libraryIdentities.size();index++){
    const auto &record=g_libraryIdentities[index];const std::string prefix="Library/Identity"+std::to_string(index);
    storeSet(g_metadata,(prefix+"Id").c_str(),record.id.c_str());storeSet(g_metadata,(prefix+"Fingerprint").c_str(),record.fingerprint.c_str());storeSet(g_metadata,(prefix+"BaseIdentity").c_str(),record.baseIdentity.c_str());storeSet(g_metadata,(prefix+"Path").c_str(),record.canonicalPath.c_str());storeSet(g_metadata,(prefix+"CurrentPath").c_str(),record.currentPath.c_str());storeSet(g_metadata,(prefix+"Retired").c_str(),record.retired?"true":"false");storeSet(g_metadata,(prefix+"PreviousPathCount").c_str(),std::to_string(record.previousPaths.size()).c_str());
    for(size_t item=0;item<record.previousPaths.size();item++)storeSet(g_metadata,(prefix+"PreviousPath"+std::to_string(item)).c_str(),record.previousPaths[item].c_str());
  }
  g_libraryIdentitiesDirty=false;
}

static bool identityPathExists(const LibraryIdentityRecord &record){struct stat info{};return !record.retired&&!record.currentPath.empty()&&stat(record.currentPath.c_str(),&info)==0&&S_ISREG(info.st_mode)&&canonicalGamePath(record.currentPath)==record.canonicalPath;}

static void assignStableIdentity(Game &game,bool reuseMissingIdentity=true){
  game.canonicalPath=canonicalGamePath(game.path);game.baseIdentity=game.gameCode.size()==4?"nds:"+foldedKey(game.gameCode):"anonymous:"+hexFingerprint(game.fingerprint);
  const std::string fingerprint=hexFingerprint(game.fingerprint);auto compatible=[&](const LibraryIdentityRecord &record){return !record.baseIdentity.empty()?record.baseIdentity==game.baseIdentity:record.fingerprint==fingerprint;};
  LibraryIdentityRecord *match=nullptr;bool changed=false;
  for(auto &record:g_libraryIdentities){
    if(record.retired||g_claimedLibraryIds.count(record.id)||record.canonicalPath!=game.canonicalPath)continue;
    if(compatible(record)){match=&record;break;}
    game.allowLegacyMigration=false;rememberPreviousPath(record,record.currentPath);record.currentPath.clear();record.retired=true;g_reservedLibraryIds.erase(record.id);changed=true;
  }
  if(!match&&reuseMissingIdentity){const std::string scope=identityScope(game.canonicalPath);for(auto &record:g_libraryIdentities){if(g_claimedLibraryIds.count(record.id)||scope.empty()||identityScope(record.canonicalPath)!=scope||record.fingerprint!=fingerprint||!compatible(record))continue;if(g_reservedLibraryIds.count(record.id)){if(identityPathExists(record))continue;g_reservedLibraryIds.erase(record.id);}match=&record;break;}}
  if(!match){
    std::string stem=stableGameKey(game.gameCode,game.fingerprint),id=stem;unsigned collision=1;
    auto exists=[&](const std::string &candidate){return std::any_of(g_libraryIdentities.begin(),g_libraryIdentities.end(),[&](const auto &record){return record.id==candidate;});};while(exists(id))id=stem+"-"+std::to_string(++collision);
    g_libraryIdentities.push_back({id,fingerprint,game.baseIdentity,game.canonicalPath,normalizeLocationPath(game.path),{},false});match=&g_libraryIdentities.back();changed=true;
  }else{
    const std::string current=normalizeLocationPath(game.path);if(!match->currentPath.empty()&&pathIdentity(match->currentPath)!=pathIdentity(current))rememberPreviousPath(*match,match->currentPath);
    changed|=match->fingerprint!=fingerprint||match->baseIdentity!=game.baseIdentity||match->canonicalPath!=game.canonicalPath||match->currentPath!=current||match->retired;
    match->fingerprint=fingerprint;match->baseIdentity=game.baseIdentity;match->canonicalPath=game.canonicalPath;match->currentPath=current;match->retired=false;
  }
  g_libraryIdentitiesDirty|=changed;game.key=match->id;g_reservedLibraryIds.erase(game.key);g_claimedLibraryIds.insert(game.key);
}

static std::string stableGameKey(const std::string &code,uint64_t fingerprint) {
  char key[80]{};
  if(code.size()==4)
    snprintf(key,sizeof(key),"nds-%s-%016llx",sanitize(code).c_str(),
             (unsigned long long)fingerprint);
  else
    snprintf(key,sizeof(key),"content-%016llx",(unsigned long long)fingerprint);
  return key;
}

static void migrateIdentityFile(const char *directory,const std::string &oldKey,
                                const std::string &newKey,const char *extension) {
  if(oldKey.empty()||oldKey==newKey) return;
  const std::string oldPath=std::string(directory)+"/"+oldKey+extension;
  const std::string newPath=std::string(directory)+"/"+newKey+extension;
  struct stat oldInfo{},newInfo{};
  if(stat(oldPath.c_str(),&oldInfo)!=0||stat(newPath.c_str(),&newInfo)==0) return;
  (void)rename(oldPath.c_str(),newPath.c_str());
}

static void migrateGameIdentity(Game &game) {
  if(!game.allowLegacyMigration)return;
  const std::array<std::string,2> oldKeys{game.pathKey,game.legacyUnique?game.legacyKey:std::string{}};
  for(const std::string &oldKey:oldKeys){
    if(oldKey.empty()||oldKey==game.key) continue;
    if(!storeGet(g_titles,game.key.c_str(),"")[0]){
      const char *value=storeGet(g_titles,oldKey.c_str(),"");
      if(value[0]) storeSet(g_titles,game.key.c_str(),value);
    }
    if(!storeGet(g_recent,game.key.c_str(),"")[0]){
      const char *value=storeGet(g_recent,oldKey.c_str(),"");
      if(value[0]) storeSet(g_recent,game.key.c_str(),value);
    }
    migrateIdentityFile(COVERS_DIR,oldKey,game.key,".png");
    migrateIdentityFile(GAMECFG_DIR,oldKey,game.key,".ini");
  }
}

static const char *gameStoreGet(Store &store, const Game &game, const char *def) {
  const char *value = storeGet(store, game.key.c_str(), "");
  if(*value) return value;
  value=storeGet(store,game.pathKey.c_str(),"");
  if(*value) return value;
  if(game.legacyUnique&&!game.legacyKey.empty()){
    value=storeGet(store,game.legacyKey.c_str(),"");
    if(*value) return value;
  }
  return def;
}

static bool gameFileExists(const char *dir, const Game &game, const char *extension) {
  if (regularFileExists(std::string(dir) + "/" + game.key + extension))
    return true;
  if (!game.pathKey.empty() && regularFileExists(std::string(dir) + "/" + game.pathKey + extension))
    return true;
  return game.legacyUnique && !game.legacyKey.empty() &&
         regularFileExists(std::string(dir) + "/" + game.legacyKey + extension);
}

static std::vector<std::string> coverCandidatePaths(const Game &g);

// The names in the covers folder, to look for the files of many games at once.
static std::unordered_set<std::string> listCoverFiles(){
  std::unordered_set<std::string> files;
  if(DIR *directory=opendir(COVERS_DIR)){
    while(dirent *entry=readdir(directory)) files.insert(foldedKey(entry->d_name));
    closedir(directory);
  }
  return files;
}
static bool hasCoverFile(const Game &game,const std::unordered_set<std::string> &files){
  const auto paths=coverCandidatePaths(game);
  return std::any_of(paths.begin(),paths.end(),[&](const std::string &path){
    return files.count(foldedKey(path.substr(strlen(COVERS_DIR)+1)))!=0; });
}

struct LibraryScanState {
  std::mutex mutex;
  std::deque<Game> ready;
  Store refreshedMetadata;
  std::atomic<bool> cancel{false};
  std::atomic<bool> done{false};
  bool replace=true;
  bool cleared=false;
  size_t unsortedPublished=0;
  std::unordered_map<std::string,std::string> sourceStableIds;
  std::vector<std::string> completedSources;
  std::unordered_set<std::string> foundPaths;
  std::unordered_set<std::string> coverFiles;
  std::thread worker;
};
static std::shared_ptr<LibraryScanState> g_libraryScan;

static void wakeUiFromWorker(int code){
  if(!g_sdlReady)return;
  SDL_Event event{};event.type=SDL_USEREVENT;event.user.code=code;SDL_PushEvent(&event);
}
static void usbStatusWake(void*){wakeUiFromWorker(0x55534248);}

static void libraryScanWorker(const std::shared_ptr<LibraryScanState> &state,
                              std::vector<std::string> sources,Store titles,
                              Store recent,Store metadata){
  state->coverFiles=listCoverFiles();
  std::unordered_set<std::string> seenPaths;
  auto publish=[&](Game game){
    if(state->cancel.load())return;
    std::lock_guard<std::mutex> lock(state->mutex);
    state->ready.emplace_back(std::move(game));
    if(state->ready.size()==1||state->ready.size()%8==0)wakeUiFromWorker(0x5343414e);
  };
  for(const std::string &source:sources){
    if(state->cancel.load())break;
    DIR *directory=opendir(source.c_str());if(!directory)continue;
    state->completedSources.push_back(normalizeLocationPath(source));
    while(!state->cancel.load()){
      dirent *entry=readdir(directory);if(!entry)break;
      if(entry->d_name[0]=='.'||!hasGameExtension(entry->d_name))continue;
      const std::string full=join(source,entry->d_name);
      struct stat info{};
      if(stat(full.c_str(),&info)!=0||!S_ISREG(info.st_mode)||!seenPaths.insert(pathIdentity(full)).second)continue;
      Game game;game.file=entry->d_name;game.path=full;game.legacyKey=sanitize(game.file);
      const auto sourceId=state->sourceStableIds.find(pathIdentity(source));
      if(sourceId!=state->sourceStableIds.end())game.sourceStableId=sourceId->second;
      readNdsMetadata(full,game.headerTitle,game.gameCode);
      game.pathKey=makeGameKey(game.file,full,game.gameCode);
      game.modified=(long long)info.st_mtime;game.fileSize=(long long)info.st_size;
      const char *cached=storeGet(metadata,game.pathKey.c_str(),"");
      long long size=0,mtime=0;unsigned long long fingerprint=0;int consumed=0;
      if(sscanf(cached,"%lld,%lld,%llx%n",&size,&mtime,&fingerprint,&consumed)==3&&cached[consumed]==0&&
         size==game.fileSize&&mtime==game.modified)game.fingerprint=(uint64_t)fingerprint;
      if(!game.fingerprint)game.fingerprint=fingerprintGameFile(full,info);
      game.key=stableGameKey(game.gameCode,game.fingerprint);
      char cache[96];snprintf(cache,sizeof(cache),"%lld,%lld,%016llx",game.fileSize,game.modified,
                              (unsigned long long)game.fingerprint);
      storeSet(state->refreshedMetadata,game.pathKey.c_str(),cache);
      const char *custom=storeGet(titles,game.key.c_str(),"");
      if(!custom[0])custom=storeGet(titles,game.pathKey.c_str(),"");
      if(!custom[0])custom=storeGet(titles,game.legacyKey.c_str(),"");
      const std::string filenameTitle=cleanTitle(game.file);
      game.title=custom[0]?custom:(!filenameTitle.empty()?filenameTitle:game.headerTitle);
      game.region=detectRegion(game.gameCode,game.file);
      const char *played=storeGet(recent,game.key.c_str(),"");
      if(!played[0])played=storeGet(recent,game.pathKey.c_str(),"");
      if(!played[0])played=storeGet(recent,game.legacyKey.c_str(),"0");
      game.played=atoll(played);
      game.hasCfg=regularFileExists(std::string(GAMECFG_DIR)+"/"+game.key+".ini")||
                  regularFileExists(std::string(GAMECFG_DIR)+"/"+game.pathKey+".ini")||
                  regularFileExists(std::string(GAMECFG_DIR)+"/"+game.legacyKey+".ini");
      {std::lock_guard<std::mutex> lock(state->mutex);state->foundPaths.insert(pathIdentity(full));}
      publish(std::move(game));
    }
    closedir(directory);
  }
  state->done=true;wakeUiFromWorker(0x5343414e);
}

static void reloadCover(Game &g);
static void stopGameScan(){
  auto state=g_libraryScan;if(!state)return;state->cancel=true;
  if(state->worker.joinable())state->worker.join();
  g_libraryScan.reset();
  if(g_libraryIdentitiesDirty){saveLibraryIdentities();storeSave(g_metadata,METADATA_INI);storeSave(g_global,LAUNCHER_INI);}
}
static void startGameScan(std::vector<std::string> sources,bool replace=true){
  stopGameScan();if(replace)cancelQueuedCoverDecodes();g_reservedLibraryIds.clear();for(const auto &record:g_libraryIdentities)if(!record.retired)g_reservedLibraryIds.insert(record.id);
  g_claimedLibraryIds.clear();if(!replace)for(const Game &game:g_games){const bool targeted=std::any_of(sources.begin(),sources.end(),[&](const std::string &source){return pathAtOrBelow(game.path,source);});if(!targeted)g_claimedLibraryIds.insert(game.key);}
  auto state=std::make_shared<LibraryScanState>();state->replace=replace;
  for(const auto &location:SwitchStorage::ListUsbLocations()){
    const std::string root=normalizeLocationPath(location.path);
    for(const std::string &source:sources)if(pathAtOrBelow(source,root))
      state->sourceStableIds[pathIdentity(source)]=location.id;
  }
  sources.erase(std::remove_if(sources.begin(),sources.end(),[](const std::string &source){return source.rfind(UNAVAILABLE_USB_PREFIX,0)==0;}),sources.end());
  state->worker=std::thread(libraryScanWorker,state,std::move(sources),g_titles,g_recent,g_metadata);
  g_libraryScan=std::move(state);
}
static bool pumpGameScan(){
  auto state=g_libraryScan;if(!state)return false;
  std::vector<Game> batch;
  {
    std::lock_guard<std::mutex> lock(state->mutex);
    // Identity migration and per-game file checks run on the SDL thread.
    // Publish only two records per frame so a large SD/SMB library cannot
    // monopolize input/rendering while still filling the first page quickly.
    const size_t count=std::min(size_t{2},state->ready.size());
    for(size_t i=0;i<count;i++){
      batch.emplace_back(std::move(state->ready.front()));
      state->ready.pop_front();
    }
  }
  if(!batch.empty()&&state->replace&&!state->cleared){
    for(Game &game:g_games)releaseGameArtwork(game);
    g_games.clear();state->cleared=true;
  }
  for(Game &game:batch){
    assignStableIdentity(game);
    migrateGameIdentity(game);
    const char *customTitle=gameStoreGet(g_titles,game,"");const std::string filenameTitle=cleanTitle(game.file);game.title=*customTitle?customTitle:(!filenameTitle.empty()?filenameTitle:game.headerTitle);game.played=atoll(gameStoreGet(g_recent,game,"0"));game.hasCfg=gameFileExists(GAMECFG_DIR,game,".ini");
    game.hasCover=hasCoverFile(game,state->coverFiles);
    auto existing=std::find_if(g_games.begin(),g_games.end(),[&](const Game &candidate){return candidate.key==game.key;});
    if(existing==g_games.end())g_games.emplace_back(std::move(game));
    else{
      if(existing->fingerprint==game.fingerprint){
        game.cover=existing->cover;game.coverIsRomIcon=existing->coverIsRomIcon;
        game.triedCover=existing->triedCover;game.coverQueued=existing->coverQueued;
        game.coverRequest=existing->coverRequest;game.coverAt=existing->coverAt;
        game.coverUse=existing->coverUse;
        game.background=existing->background;game.backgroundUse=existing->backgroundUse;
        game.backgroundRequest=existing->backgroundRequest;
        game.backgroundQueued=existing->backgroundQueued;
        game.triedBackground=existing->triedBackground;
      }else releaseGameArtwork(*existing);
      *existing=std::move(game);
    }
  }
  if(!batch.empty()){
    state->unsortedPublished+=batch.size();
    // Keep the first (largest possible) page correctly ordered, then sort in
    // larger chunks. Sorting the whole growing vector after every two games
    // made a large library effectively quadratic during startup.
    if(g_games.size()<=24||state->unsortedPublished>=16){
      applySort();state->unsortedPublished=0;
    }else rebuildLibraryView();
  }
  bool empty=false;{std::lock_guard<std::mutex> lock(state->mutex);empty=state->ready.empty();}
  if(state->done.load()&&empty){
    if(state->worker.joinable())state->worker.join();
    if(state->replace&&!state->cleared){for(Game &game:g_games)releaseGameArtwork(game);g_games.clear();state->cleared=true;}
    if(!state->replace&&!state->completedSources.empty()){
      std::unordered_set<std::string> present;{std::lock_guard<std::mutex> lock(state->mutex);present=state->foundPaths;}
      // Entries from a successfully scanned target root which were not republished are stale.
      g_games.erase(std::remove_if(g_games.begin(),g_games.end(),[&](Game &game){const bool targeted=std::any_of(state->completedSources.begin(),state->completedSources.end(),[&](const std::string &source){return pathAtOrBelow(game.path,source);});if(!targeted||present.count(pathIdentity(game.path)))return false;releaseGameArtwork(game);return true;}),g_games.end());
    }
    std::map<std::string,size_t> counts;for(const Game &game:g_games)counts[foldedKey(game.legacyKey)]++;
    // Stable path-key migration and configuration checks already ran as each
    // record was published. Finalization only needs the now-known basename
    // uniqueness; the legacy lookup fallbacks remain available on demand.
    // Repeating three or more stat() calls per game here caused an end-of-scan
    // stall on SD and an even larger one over network-backed paths.
    for(Game &game:g_games){
      game.legacyUnique=counts[foldedKey(game.legacyKey)]==1;
      // A cover can have the name of the game's file, when only one game has it.
      if(!game.hasCover&&hasCoverFile(game,state->coverFiles)) reloadCover(game);
    }
    if(state->replace)g_metadata=std::move(state->refreshedMetadata);
    else for(const KV &entry:state->refreshedMetadata.kv)storeSet(g_metadata,entry.k.c_str(),entry.v.c_str());
    saveLibraryIdentities();storeSave(g_metadata,METADATA_INI);storeSave(g_titles,TITLES_INI);storeSave(g_recent,RECENT_INI);storeSave(g_global,LAUNCHER_INI);
    applySort();g_libraryScan.reset();
  }
  return !batch.empty();
}
static std::string coverPath(const Game &g) { return std::string(COVERS_DIR) + "/" + g.key + ".png"; }
static std::vector<std::string> coverCandidatePaths(const Game &g) {
  std::vector<std::string> paths;
  paths.emplace_back(coverPath(g));
  if(!g.pathKey.empty()){
    const std::string pathKey=std::string(COVERS_DIR)+"/"+g.pathKey+".png";
    if(pathKey!=paths.front())paths.emplace_back(pathKey);
  }
  if(g.legacyUnique&&!g.legacyKey.empty()){
    const std::string legacy=std::string(COVERS_DIR)+"/"+g.legacyKey+".png";
    if(std::find(paths.begin(),paths.end(),legacy)==paths.end())paths.emplace_back(legacy);
  }
  return paths;
}
static std::string backgroundPath(const Game &game){
  return std::string(COVERS_DIR)+"/"+game.key+".background.png";
}

static std::string artworkKey(const Game &game,const char *field){
  return "Artwork/"+game.key+"/"+field;
}

static std::string existingCoverPath(const Game &g) {
  const std::vector<std::string> paths=coverCandidatePaths(g);
  for(const std::string &path:paths)if(regularFileExists(path))return path;
  return paths.front();
}

static Game *findGameByKey(const std::string &key) {
  for (auto &game : g_games)
    if (game.key == key || game.pathKey == key) return &game;
  Game *match = nullptr;
  for (auto &game : g_games) {
    if (!game.legacyUnique || game.legacyKey != key)
      continue;
    if (match) return nullptr;
    match = &game;
  }
  return match;
}

static constexpr int COVER_REQUEST_BUDGET = 48;
static constexpr int COVER_UPLOAD_BUDGET = 2;
static constexpr size_t COVER_JOB_LIMIT = 96;
static constexpr size_t COVER_READY_LIMIT = 4;
static int g_cover_budget = 1 << 30;

struct CoverDecodeJob {
  bool background=false;
  std::string key;
  std::vector<std::string> paths;
  std::string romPath;
  Uint64 request=0;
  Uint64 epoch=0;
};
struct CoverDecodeResult {
  bool background=false;
  std::string key;
  Uint64 request=0;
  Uint64 epoch=0;
  int width=0,height=0;
  bool isRomIcon=false;
  std::vector<Uint8> pixels;
};
static std::mutex g_coverDecodeMutex;
static std::condition_variable g_coverDecodeCondition;
static std::deque<CoverDecodeJob> g_coverDecodeJobs;
static std::deque<CoverDecodeResult> g_coverDecodeReady;
static std::thread g_coverDecodeWorker;
static bool g_coverDecodeStarted=false,g_coverDecodeStop=false;
static Uint64 g_coverDecodeEpoch=1,g_coverRequestSerial=0;

static bool decodeNdsBannerIcon(const std::string &path,
                                std::vector<Uint8> &pixels) {
  const char *extension=strrchr(path.c_str(),'.');
  if(!extension||strcasecmp(extension,".nds"))return false;
  std::unique_ptr<FILE,decltype(&fclose)> file(fopen(path.c_str(),"rb"),fclose);
  if(!file||fseek(file.get(),0x68,SEEK_SET)!=0)return false;
  Uint8 offsetBytes[4]={};
  if(fread(offsetBytes,1,sizeof(offsetBytes),file.get())!=sizeof(offsetBytes))return false;
  const Uint32 bannerOffset=(Uint32)offsetBytes[0]|((Uint32)offsetBytes[1]<<8)|
      ((Uint32)offsetBytes[2]<<16)|((Uint32)offsetBytes[3]<<24);
  if(bannerOffset<0x200||fseek(file.get(),(long)bannerOffset,SEEK_SET)!=0)return false;
  std::array<Uint8,0x240> banner{};
  if(fread(banner.data(),1,banner.size(),file.get())!=banner.size())return false;
  const Uint16 version=(Uint16)banner[0]|((Uint16)banner[1]<<8);
  if(version!=1&&version!=2&&version!=3&&version!=0x103)return false;

  constexpr int width=32,height=32;
  pixels.assign((size_t)width*height*4,0);
  bool visible=false;
  for(int tileY=0;tileY<4;tileY++)for(int tileX=0;tileX<4;tileX++){
    const size_t tileOffset=0x20+(size_t)(tileY*4+tileX)*32;
    for(int row=0;row<8;row++)for(int column=0;column<8;column++){
      const Uint8 packed=banner[tileOffset+(size_t)row*4+(size_t)column/2];
      const Uint8 paletteIndex=(column&1)?packed>>4:packed&0x0f;
      const int x=tileX*8+column,y=tileY*8+row;
      Uint8 *destination=pixels.data()+((size_t)y*width+x)*4;
      if(!paletteIndex)continue;
      const size_t paletteOffset=0x220+(size_t)paletteIndex*2;
      const Uint16 color=(Uint16)banner[paletteOffset]|
          ((Uint16)banner[paletteOffset+1]<<8);
      destination[0]=(Uint8)(((color&0x1f)*255+15)/31);
      destination[1]=(Uint8)((((color>>5)&0x1f)*255+15)/31);
      destination[2]=(Uint8)((((color>>10)&0x1f)*255+15)/31);
      destination[3]=255;visible=true;
    }
  }
  if(!visible)pixels.clear();
  return visible;
}

static CoverDecodeResult decodeCover(const CoverDecodeJob &job) {
  CoverDecodeResult result;result.key=job.key;result.background=job.background;result.request=job.request;result.epoch=job.epoch;
  // All cover filesystem probing stays on this worker.  A page change only
  // queues candidate names and never blocks rendering on SD stat/open calls.
  SDL_Surface *source=nullptr;
  for(const std::string &path:job.paths){
    source=IMG_Load(path.c_str());
    if(source)break;
  }
  if(!source&&!job.background&&decodeNdsBannerIcon(job.romPath,result.pixels)){
    result.width=32;result.height=32;result.isRomIcon=true;
    return result;
  }
  if(!source||source->w<1||source->h<1||source->w>8192||source->h>8192||
     (Uint64)source->w*(Uint64)source->h>16ull*1024*1024){
    if(source)SDL_FreeSurface(source);
    return result;
  }
  const int maxWidth=job.background?1280:360,maxHeight=job.background?720:540;
  int width=source->w,height=source->h;
  if(width>maxWidth){height=(int)((long long)height*maxWidth/width);width=maxWidth;}
  if(height>maxHeight){width=(int)((long long)width*maxHeight/height);height=maxHeight;}
  width=std::max(1,width);height=std::max(1,height);
  SDL_Surface *rgba=SDL_CreateRGBSurfaceWithFormat(0,width,height,32,SDL_PIXELFORMAT_RGBA32);
  if(!rgba){SDL_FreeSurface(source);return result;}
  SDL_BlendMode blend=SDL_BLENDMODE_NONE;SDL_GetSurfaceBlendMode(source,&blend);
  SDL_SetSurfaceBlendMode(source,SDL_BLENDMODE_NONE);
  const bool converted=SDL_BlitScaled(source,nullptr,rgba,nullptr)==0;
  SDL_SetSurfaceBlendMode(source,blend);SDL_FreeSurface(source);
  if(!converted){SDL_FreeSurface(rgba);return result;}
  const bool mustLock=SDL_MUSTLOCK(rgba);
  if(mustLock&&SDL_LockSurface(rgba)!=0){SDL_FreeSurface(rgba);return result;}
  result.pixels.resize((size_t)width*(size_t)height*4);
  for(int row=0;row<height;row++)
    memcpy(result.pixels.data()+(size_t)row*(size_t)width*4,
           (const Uint8*)rgba->pixels+(size_t)row*(size_t)rgba->pitch,
           (size_t)width*4);
  if(mustLock)SDL_UnlockSurface(rgba);
  SDL_FreeSurface(rgba);result.width=width;result.height=height;
  return result;
}

static void coverDecodeThread() {
  for(;;){
    CoverDecodeJob job;
    {
      std::unique_lock<std::mutex> lock(g_coverDecodeMutex);
      g_coverDecodeCondition.wait(lock,[]{return g_coverDecodeStop||
          (!g_coverDecodeJobs.empty()&&g_coverDecodeReady.size()<COVER_READY_LIMIT);});
      if(g_coverDecodeStop)return;
      job=std::move(g_coverDecodeJobs.front());g_coverDecodeJobs.pop_front();
    }
    CoverDecodeResult result=decodeCover(job);bool publish=false;
    {
      std::lock_guard<std::mutex> lock(g_coverDecodeMutex);
      if(!g_coverDecodeStop&&job.epoch==g_coverDecodeEpoch){
        g_coverDecodeReady.emplace_back(std::move(result));publish=true;
      }
    }
    if(publish)wakeUiFromWorker(0x434f5652);
  }
}

static void startCoverDecodeWorker() {
  std::lock_guard<std::mutex> lock(g_coverDecodeMutex);
  if(g_coverDecodeStarted)return;
  g_coverDecodeStop=false;g_coverDecodeStarted=true;
  g_coverDecodeWorker=std::thread(coverDecodeThread);
}

static void stopCoverDecodeWorker() {
  {
    std::lock_guard<std::mutex> lock(g_coverDecodeMutex);
    if(!g_coverDecodeStarted)return;
    g_coverDecodeStop=true;g_coverDecodeJobs.clear();g_coverDecodeReady.clear();
  }
  g_coverDecodeCondition.notify_all();
  if(g_coverDecodeWorker.joinable())g_coverDecodeWorker.join();
  std::lock_guard<std::mutex> lock(g_coverDecodeMutex);
  g_coverDecodeStarted=false;
}

static void cancelQueuedCoverDecodes() {
  {
    std::lock_guard<std::mutex> lock(g_coverDecodeMutex);
    ++g_coverDecodeEpoch;g_coverDecodeJobs.clear();g_coverDecodeReady.clear();
  }
  for(Game &game:g_games){game.coverQueued=game.backgroundQueued=false;game.coverRequest=game.backgroundRequest=0;}
  g_coverDecodeCondition.notify_all();
}

static void queueCoverDecode(Game &game,bool priority,bool background=false) {
  bool &queued=background?game.backgroundQueued:game.coverQueued;
  bool &tried=background?game.triedBackground:game.triedCover;
  Uint64 &request=background?game.backgroundRequest:game.coverRequest;
  if((background?game.background:game.cover)||tried) return;
  if(queued){
    if(priority){
      std::lock_guard<std::mutex> lock(g_coverDecodeMutex);
      const auto found=std::find_if(g_coverDecodeJobs.begin(),g_coverDecodeJobs.end(),
          [&](const CoverDecodeJob &job){return job.request==request;});
      if(found!=g_coverDecodeJobs.end()&&found!=g_coverDecodeJobs.begin()){
        CoverDecodeJob job=std::move(*found);g_coverDecodeJobs.erase(found);
        g_coverDecodeJobs.emplace_front(std::move(job));g_coverDecodeCondition.notify_one();
      }
    }
    return;
  }
  if(g_cover_budget<=0)return;
  --g_cover_budget;
  CoverDecodeJob job;job.key=game.key;job.background=background;
  job.paths=background?std::vector<std::string>{backgroundPath(game)}:coverCandidatePaths(game);
  if(!background) job.romPath=game.path;
  job.request=++g_coverRequestSerial;request=job.request;queued=true;
  CoverDecodeJob dropped;bool didDrop=false;
  {
    std::lock_guard<std::mutex> lock(g_coverDecodeMutex);job.epoch=g_coverDecodeEpoch;
    if(g_coverDecodeJobs.size()>=COVER_JOB_LIMIT){
      dropped=std::move(g_coverDecodeJobs.back());g_coverDecodeJobs.pop_back();didDrop=true;
    }
    if(priority)g_coverDecodeJobs.emplace_front(std::move(job));
    else g_coverDecodeJobs.emplace_back(std::move(job));
  }
  if(didDrop) if(Game *old=findGameByKey(dropped.key)){
    Uint64 &oldRequest=dropped.background?old->backgroundRequest:old->coverRequest;
    if(oldRequest==dropped.request){
      (dropped.background?old->backgroundQueued:old->coverQueued)=false;
      oldRequest=0;
    }
  }
  g_coverDecodeCondition.notify_one();
}

static void touchCover(Game &g) {
  if (g.cover) g.coverUse = ++g_coverUseSerial;
}

static void evictLeastRecentlyUsedCover() {
  Game *victim = nullptr;
  for (auto &candidate : g_games)
    if (candidate.cover && (!victim || candidate.coverUse < victim->coverUse)) victim = &candidate;
  if (!victim) return;
  SDL_DestroyTexture(victim->cover);
  victim->cover = nullptr;
  victim->coverIsRomIcon = false;
  victim->coverUse = 0;
  victim->triedCover = false;
}

static void installCover(Game &g, SDL_Texture *cover, bool isRomIcon) {
  if (!cover) return;
  size_t resident = 0;
  for (const auto &candidate : g_games) if (candidate.cover) resident++;
  if (resident >= COVER_CACHE_LIMIT) evictLeastRecentlyUsedCover();
  g.cover = cover;
  g.coverIsRomIcon = isRomIcon;
  g.coverAt = SDL_GetTicks();
  touchCover(g);
}

static void installBackground(Game &game,SDL_Texture *texture){
  size_t resident=0;
  Game *victim=nullptr;
  for(Game &candidate:g_games){
    if(!candidate.background) continue;
    ++resident;
    if(candidate.key==g_backgroundCurrent||candidate.key==g_backgroundPrevious) continue;
    if(!victim||candidate.backgroundUse<victim->backgroundUse) victim=&candidate;
  }
  if(resident>=BACKGROUND_CACHE_LIMIT){
    if(!victim){ SDL_DestroyTexture(texture); return; }
    SDL_DestroyTexture(victim->background);victim->background=nullptr;
    victim->backgroundUse=0;victim->triedBackground=false;
  }
  game.background=texture;game.backgroundUse=++g_coverUseSerial;
}

static SDL_Texture *uploadCoverTexture(const CoverDecodeResult &result) {
  if(result.width<1||result.height<1||result.pixels.empty()||!g_ren)return nullptr;
  SDL_Texture *texture=SDL_CreateTexture(g_ren,SDL_PIXELFORMAT_RGBA32,
                                        SDL_TEXTUREACCESS_STATIC,
                                        result.width,result.height);
  if(texture&&SDL_UpdateTexture(texture,nullptr,result.pixels.data(),result.width*4)!=0){
    SDL_DestroyTexture(texture);texture=nullptr;
  }
  if(!texture){
    SDL_Surface *surface=SDL_CreateRGBSurfaceWithFormatFrom(
        const_cast<Uint8*>(result.pixels.data()),result.width,result.height,
        32,result.width*4,SDL_PIXELFORMAT_RGBA32);
    if(surface){texture=SDL_CreateTextureFromSurface(g_ren,surface);SDL_FreeSurface(surface);}
  }
  if(texture)SDL_SetTextureBlendMode(texture,SDL_BLENDMODE_BLEND);
  if(texture&&result.isRomIcon)SDL_SetTextureScaleMode(texture,SDL_ScaleModeNearest);
  return texture;
}

static void pumpCoverDecodeResults() {
  int uploads=0,processed=0;
  while(processed<12){
    CoverDecodeResult result;
    {
      std::lock_guard<std::mutex> lock(g_coverDecodeMutex);
      if(g_coverDecodeReady.empty())break;
      if(!g_coverDecodeReady.front().pixels.empty()&&uploads>=COVER_UPLOAD_BUDGET)break;
      result=std::move(g_coverDecodeReady.front());g_coverDecodeReady.pop_front();
    }
    g_coverDecodeCondition.notify_one();++processed;
    Game *game=findGameByKey(result.key);
    if(!game||(result.background?game->backgroundRequest:game->coverRequest)!=result.request)continue;
    (result.background?game->backgroundQueued:game->coverQueued)=false;
    (result.background?game->triedBackground:game->triedCover)=true;
    if(!result.pixels.empty()){
      SDL_Texture *texture=uploadCoverTexture(result);++uploads;
      if(texture){
        if(result.background) installBackground(*game,texture);
        else installCover(*game,texture,result.isRomIcon);
      }
    }
  }
}

static void ensureCover(Game &g,bool priority=false) {
  if (g.cover) { touchCover(g); return; }
  queueCoverDecode(g,priority);
}
static void reloadCover(Game &g) {
  if (g.cover) { SDL_DestroyTexture(g.cover); g.cover = nullptr; }
  g.hasCover=regularFileExists(existingCoverPath(g));
  g.coverIsRomIcon=false;g.coverUse=0;g.triedCover=false;g.coverQueued=false;g.coverRequest=0;
  g_cover_budget=std::max(g_cover_budget,1);queueCoverDecode(g,true);
}

static void reloadBackground(Game &game){
  if(game.background) SDL_DestroyTexture(game.background);
  game.background=nullptr;game.backgroundUse=0;game.triedBackground=false;
  game.backgroundQueued=false;game.backgroundRequest=0;
}

static SDL_Rect fitArtworkRect(int width,int height,const SDL_Rect &bounds){
  if(width<1||height<1||bounds.w<1||bounds.h<1) return {bounds.x,bounds.y,0,0};
  int w=bounds.w,h=std::max(1,(int)((long long)height*w/width));
  if(h>bounds.h){ h=bounds.h;w=std::max(1,(int)((long long)width*h/height)); }
  return {bounds.x+(bounds.w-w)/2,bounds.y+(bounds.h-h)/2,w,h};
}

static void drawBackgroundArtwork(const std::string &key,Uint8 alpha){
  Game *game=findGameByKey(key);
  if(!game||!alpha) return;
  SDL_Texture *texture=game->background?game->background:game->triedBackground&&!game->coverIsRomIcon?game->cover:nullptr;
  if(!texture) return;
  if(game->background) game->backgroundUse=++g_coverUseSerial;
  else touchCover(*game);
  int width=0,height=0;SDL_QueryTexture(texture,nullptr,nullptr,&width,&height);
  if(width<1||height<1) return;
  SDL_Rect src{0,0,width,height},destination{0,0,SW,SH};
  if((long long)width*SH>(long long)height*SW){src.w=height*SW/SH;src.x=(width-src.w)/2;}
  else {src.h=width*SH/SW;src.y=(height-src.h)/2;}
  SDL_SetTextureColorMod(texture,205,205,205);SDL_SetTextureAlphaMod(texture,alpha);
  SDL_RenderCopy(g_ren,texture,&src,&destination);
  SDL_SetTextureColorMod(texture,255,255,255);SDL_SetTextureAlphaMod(texture,255);
}

static void drawClassicBackground(){
  Game *target=findGameByKey(g_backgroundTarget);
  bool ready=!target;
  if(target){
    if(target->background) target->backgroundUse=++g_coverUseSerial;
    else queueCoverDecode(*target,true,true);
    if(target->triedBackground&&!target->background) ensureCover(*target,true);
    ready=target->background||(target->triedBackground&&(target->cover||target->triedCover));
  }
  if(ready&&g_backgroundCurrent!=g_backgroundTarget){
    g_backgroundPrevious=g_backgroundCurrent;g_backgroundCurrent=g_backgroundTarget;
    g_backgroundSince=SDL_GetTicks();
  }
  const Uint32 elapsed=SDL_GetTicks()-g_backgroundSince;
  const Uint8 alpha=!g_uiAnimations||elapsed>=300?255:(Uint8)(elapsed*255/300);
  if(alpha==255) g_backgroundPrevious.clear();
  else g_interactionAnimationUntil=SDL_GetTicks()+100;
  drawBackgroundArtwork(g_backgroundPrevious,255);
  drawBackgroundArtwork(g_backgroundCurrent,alpha);
  fillRect(0,0,SW,SH,{0,0,0,25});
  drawGradient({0,0,SW*2/3,SH},{0,0,0,120},{0,0,0,0},true);
  drawGradient({0,SH/2,SW,SH-SH/2},{0,0,0,0},{0,0,0,220});
}

// The icon in a game's file is pixel art: each of its pixels covers the same number of the output's.
static void drawIcon(const Game &game,float centerX,float centerY,float room){
  constexpr int pixels=32;
  const auto aligned=[](float value){ return std::round(value*g_uiScale)/g_uiScale; };
  const float size=std::max(1.f,std::floor(room*g_uiScale/pixels))*pixels/g_uiScale;
  const SDL_FRect rect{aligned(centerX-size/2),aligned(centerY-size/2),size,size};
  ui::Round({rect.x-2,rect.y-1,rect.w+4,rect.h+5},12,{0,0,0,80});
  ui::Picture(game.cover,rect,10,true);
}
// Draws a game's picture whole, over itself out of focus.
static void drawOnCard(const Game &game,const SDL_FRect &rect,float radius){
  const float side=std::min(rect.w,rect.h),inset=std::max(8.f,side*.06f);
  if(!game.coverIsRomIcon){ ui::Framed(game.cover,rect,radius,inset); return; }
  ui::Blurred(game.cover,rect,radius);
  drawIcon(game,rect.x+rect.w/2,rect.y+rect.h/2,side-inset*2);
}

static bool promptTextMode(const char *header, const char *initial, char *out, size_t outSize,
                           bool password, bool allowEmpty,
                           const char *subText=nullptr, const char *guideText=nullptr) {
  SwkbdConfig kbd;
  out[0] = 0;
  if (R_FAILED(swkbdCreate(&kbd, 0))) return false;
  if(password) swkbdConfigMakePresetPassword(&kbd); else swkbdConfigMakePresetDefault(&kbd);
  if (header) swkbdConfigSetHeaderText(&kbd, header);
  if (subText) swkbdConfigSetSubText(&kbd, tr(subText));
  if (guideText) swkbdConfigSetGuideText(&kbd, tr(guideText));
  if (initial && *initial) swkbdConfigSetInitialText(&kbd, initial);
  swkbdConfigSetStringLenMax(&kbd, (u32)(outSize - 1));
  Result rc = swkbdShow(&kbd, out, outSize);
  swkbdClose(&kbd);
  return R_SUCCEEDED(rc) && (allowEmpty || out[0]);
}
static bool promptText(const char *header, const char *initial, char *out, size_t outSize) {
  return promptTextMode(header,initial,out,outSize,false,false);
}

static void beginScreenFx(){ g_fxT = SDL_GetTicks(); g_footHits.clear(); g_libraryTriggers={}; }
static void drawFadeIn(){
  if(!g_uiAnimations) return;
  const int D = 160; int el = (int)(SDL_GetTicks() - g_fxT);
  if (el < D) fillRect(0,0,SW,SH,(SDL_Color){0,0,0,(Uint8)(200*(D-el)/D)});
}

// Where a page's content goes: below the header, beside the categories in the settings.
static SDL_FRect pagePanel(){
  const float x=ui::Margin()+(g_rail?ui::RailWidth()+ui::RAIL_GAP:0);
  return {x,ui::TOP,SW-ui::Margin()-x,SH-ui::TOP-footerHeight()-22};
}
static SDL_FRect drawPageFrame(const std::string &title,const std::string &detail={},const std::string &context={}){
  clearUiBackground();
  fillRect(0,0,SW,SH,{6,11,21,110});
  if(!g_rail) ui::PageHeader(title,detail,context);
  else {
    std::vector<ui::Category> categories=g_rail->categories;
    for(ui::Category &category:categories) category.label=uiText(category.label.c_str());
    const std::string &category=categories[g_rail->selected].label;
    if(g_rail->depth>1) ui::PageHeader(title,category,context);
    // The categories of an upright page are only icons.
    else ui::PageHeader(g_launcherPortrait?category:uiText("Settings"),uiText(g_rail->detail.c_str()),context);
    ui::DrawCategories(categories,g_rail->selected,g_rail->focused);
  }
  return pagePanel();
}

// What an event does to the settings' categories: nothing, something, or the page has to close.
enum class RailInput { Page, Handled, Leave };
static RailInput railInput(const SDL_Event &event,TouchKind touch,int x,int y,bool leftChangesValue){
  if(!g_rail) return RailInput::Page;
  Rail &rail=*g_rail;
  const int count=(int)rail.categories.size();
  const auto show=[&](int index){ rail.jump=(index+count)%count; return RailInput::Leave; };
  if(touch==TOUCH_TAP){
    for(int index=0;index<count;index++){
      if(!ui::Contains(ui::CategoryRect(index,count),(float)x,(float)y)) continue;
      uiAudioPlay(UiSound::Navigate);
      rail.focused=false;
      return index==rail.selected&&rail.depth<=1?RailInput::Handled:show(index);
    }
    const SDL_FRect panel=pagePanel();
    if(ui::Contains(panel,(float)x,(float)y)) rail.focused=false;
    return RailInput::Page;
  }
  if(event.type!=SDL_CONTROLLERBUTTONDOWN) return RailInput::Page;
  const int button=event.cbutton.button;
  if(button==SDL_CONTROLLER_BUTTON_LEFTSHOULDER) return show(rail.selected-1);
  if(button==SDL_CONTROLLER_BUTTON_RIGHTSHOULDER) return show(rail.selected+1);
  if(rail.focused){
    if(button==SDL_CONTROLLER_BUTTON_DPAD_UP) return show(rail.selected-1);
    if(button==SDL_CONTROLLER_BUTTON_DPAD_DOWN) return show(rail.selected+1);
    if(button==SDL_CONTROLLER_BUTTON_DPAD_RIGHT||button==BTN_CONFIRM) rail.focused=false;
    else if(button==BTN_X&&rail.info) rail.info(rail.selected);
    else if(button==BTN_CANCEL){ rail.left=true; return RailInput::Leave; }
    return RailInput::Handled;
  }
  if((button==BTN_CANCEL&&rail.depth<=1)||(button==SDL_CONTROLLER_BUTTON_DPAD_LEFT&&!leftChangesValue)){
    rail.focused=true;
    return RailInput::Handled;
  }
  return RailInput::Page;
}

static void drawPageHints(const std::vector<FootItem> &items){
  if(!g_rail||!g_rail->focused) drawFooterHints(items);
  else drawFooterHints({{"A","Open"},{"X","Info"},{"B","Back"}});
}

static void drawRows(ui::List &list,int selection,const std::function<ui::Row(int)> &row){
  list.Draw(g_rail&&g_rail->focused?-1:selection,row);
}

// What an event does on a page of rows. Moves the selection by itself.
struct RowInput {
  enum Kind { None, Back, Choose, Step, Button } kind=None;
  int value=0;   // the direction of Step, or the controller button
};
static RowInput rowInput(const SDL_Event &event,const ui::List &list,int count,int &sel,
                         const std::function<ui::Row(int)> &row){
  pumpStick(event);
  int x=0,y=0;
  const TouchKind touch=touchFeed(event,&x,&y);
  const ui::Row current=count?row(sel):ui::Row{};
  const bool stepped=count&&current.kind==ui::Row::Stepped&&current.enabled;
  switch(railInput(event,touch,x,y,stepped)){
    case RailInput::Leave: return {RowInput::Back};
    case RailInput::Handled: return {};
    case RailInput::Page: break;
  }
  if(touch==TOUCH_SCROLL_UP||touch==TOUCH_SCROLL_DOWN){
    const int previous=sel;
    sel=std::clamp(sel+(touch==TOUCH_SCROLL_UP?1:-1)*g_touchScrollSteps,0,std::max(0,count-1));
    if(sel!=previous) uiAudioPlay(UiSound::Navigate);
    return {};
  }
  if(touch==TOUCH_TAP){
    if(y<ui::TOP-8) return {RowInput::Back};
    const int hit=list.Hit((float)x,(float)y);
    if(hit<0) return {};
    sel=hit;
    const ui::Row item=row(hit);
    if(!item.enabled) return {};
    uiAudioPlay(UiSound::Confirm);
    const int arrow=list.HitArrow(item,(float)x);
    return arrow?RowInput{RowInput::Step,arrow}:RowInput{RowInput::Choose};
  }
  if(event.type!=SDL_CONTROLLERBUTTONDOWN) return {};
  const int button=event.cbutton.button;
  switch(button){
    case SDL_CONTROLLER_BUTTON_DPAD_UP:
    case SDL_CONTROLLER_BUTTON_DPAD_DOWN:
      for(int step=0;step<count;step++){
        sel=(sel+(button==SDL_CONTROLLER_BUTTON_DPAD_UP?count-1:1))%count;
        if(row(sel).enabled) break;
      }
      return {};
    case SDL_CONTROLLER_BUTTON_DPAD_LEFT:
    case SDL_CONTROLLER_BUTTON_DPAD_RIGHT:
      return stepped?RowInput{RowInput::Step,button==SDL_CONTROLLER_BUTTON_DPAD_LEFT?-1:1}:RowInput{};
    case BTN_CONFIRM: return count&&current.enabled?RowInput{RowInput::Choose}:RowInput{};
    case BTN_CANCEL: return {RowInput::Back};
    default: return {RowInput::Button,button};
  }
}

// What is being done, on an otherwise empty screen.
static void drawStatus(const std::string &title,const std::string &detail,double progress=-1,const std::string &extra={}){
  clearUiBackground();
  fillRect(0,0,SW,SH,{6,11,21,110});
  constexpr float inset=40;
  const float width=ui::PopupWidth(840);
  const float height=150+(progress>=0?46:0)+(extra.empty()?0:34);
  const float x=(SW-width)/2,y=std::round((SH-height)/2);
  ui::Round({x,y,width,height},22,ui::TILE);
  ui::Line({x+inset,y+34,width-inset*2,40},title,27,ui::INK,0,true,true);
  ui::Line({x+inset,y+84,width-inset*2,32},detail,20,ui::SOFT,0,true);
  float bottom=y+140;
  if(progress>=0){
    ui::Progress({x+inset,bottom,width-inset*2,12},progress);
    bottom+=30;
  }
  ui::Line({x+inset,bottom-4,width-inset*2,28},extra,18,ui::SOFT,0);
}

struct FileClipboard {
  std::string path;
  bool move=false;
};
static FileClipboard g_fileClipboard;

static bool filesystemRoot(const std::string &path) {
  std::string normalized=normalizeLocationPath(path);
  size_t colon=normalized.find(':');
  if(colon==std::string::npos) return normalized=="/";
  for(size_t i=colon+1;i<normalized.size();i++) if(normalized[i]!='/') return false;
  return true;
}

static std::string parentFolder(const std::string &path) {
  std::string normalized=normalizeLocationPath(path);
  if(filesystemRoot(normalized)) return {};
  size_t slash=normalized.find_last_of('/');
  if(slash==std::string::npos) return {};
  size_t colon=normalized.find(':');
  if(colon!=std::string::npos && slash<=colon+1) return normalized.substr(0,colon+2);
  return normalized.substr(0,slash);
}

static std::string fileNameOf(const std::string &path) {
  std::string normalized=normalizeLocationPath(path);
  size_t slash=normalized.find_last_of('/');
  return slash==std::string::npos?normalized:normalized.substr(slash+1);
}

static std::string deviceOf(const std::string &path) {
  size_t colon=path.find(':');
  return foldedKey(colon==std::string::npos?std::string{}:path.substr(0,colon));
}

static bool pathAtOrBelow(const std::string &path,const std::string &root) {
  std::string candidate=pathIdentity(path), base=pathIdentity(root);
  if(base.empty()||candidate.size()<base.size()||candidate.compare(0,base.size(),base)!=0) return false;
  if(candidate.size()==base.size()) return true;
  return base.back()=='/'||candidate[base.size()]=='/';
}


static bool replacePathPrefix(std::string &path,const std::string &oldPath,const std::string &newPath) {
  const std::string normalizedOld=normalizeLocationPath(oldPath);
  const std::string normalizedNew=normalizeLocationPath(newPath);
  const std::string normalizedPath=normalizeLocationPath(path);
  const std::string oldIdentity=pathIdentity(normalizedOld);
  const std::string identity=pathIdentity(normalizedPath);
  if(oldIdentity.empty()||identity.size()<oldIdentity.size()||
     identity.compare(0,oldIdentity.size(),oldIdentity)!=0) return false;
  if(identity.size()!=oldIdentity.size()&&oldIdentity.back()!='/'&&
     identity[oldIdentity.size()]!='/') return false;
  const std::string replaced=identity.size()==oldIdentity.size()?normalizedNew:
      normalizeLocationPath(normalizedNew+normalizedPath.substr(normalizedOld.size()));
  if(pathIdentity(replaced)==identity) return false;
  path=replaced;return true;
}

static void replaceSavedPathPrefix(const std::string &oldPath,const std::string &newPath) {
  auto replace=[&](std::vector<std::string> &paths){
    for(auto &path:paths) replacePathPrefix(path,oldPath,newPath);
  };
  auto sources=loadGameSources(); replace(sources); saveGameSources(sources);
  auto favorites=loadFavoriteFolders(); replace(favorites); saveFavoriteFolders(favorites);
  if(!g_fileClipboard.path.empty()) replacePathPrefix(g_fileClipboard.path,oldPath,newPath);
  g_rescanAfterSettings=true;
}

static bool migrateV109SmbPaths() {
  bool changed=false,identitiesChanged=false;
  for(const auto &share:loadSmbSharesFromStore()){
    const std::string oldRoot="cemusmb_"+share.id+":/";
    const std::string newRoot=SwitchStorage::SmbRootPath(share.id);
    if(newRoot.empty()||pathIdentity(oldRoot)==pathIdentity(newRoot))continue;
    for(auto &entry:g_global.kv){
      const bool gamePath=entry.k.rfind("Wrapper/GamePath",0)==0;
      const bool favoritePath=entry.k.rfind("Browser/Favorite",0)==0;
      if((gamePath||favoritePath)&&replacePathPrefix(entry.v,oldRoot,newRoot))changed=true;
    }
    for(auto &record:g_libraryIdentities){
      identitiesChanged|=replacePathPrefix(record.canonicalPath,oldRoot,newRoot);
      identitiesChanged|=replacePathPrefix(record.currentPath,oldRoot,newRoot);
      for(auto &path:record.previousPaths)
        identitiesChanged|=replacePathPrefix(path,oldRoot,newRoot);
    }
  }
  g_libraryIdentitiesDirty|=identitiesChanged;
  return changed||identitiesChanged;
}

static void removeSavedPathsBelow(const std::string &root) {
  auto sources=loadGameSources();
  sources.erase(std::remove_if(sources.begin(),sources.end(),[&](const std::string &path){ return pathAtOrBelow(path,root); }),sources.end());
  saveGameSources(sources);
  auto favorites=loadFavoriteFolders();
  favorites.erase(std::remove_if(favorites.begin(),favorites.end(),[&](const std::string &path){ return pathAtOrBelow(path,root); }),favorites.end());
  saveFavoriteFolders(favorites);
  if(!g_fileClipboard.path.empty()&&pathAtOrBelow(g_fileClipboard.path,root)) g_fileClipboard={};
  g_rescanAfterSettings=true;
}

static bool validEntryName(const std::string &name) {
  if(name.empty()||name=="."||name==".."||name.size()>255) return false;
  for(unsigned char c:name) if(c<' '||c=='/'||c=='\\'||c==':') return false;
  return true;
}

static bool removeTreeInternal(const std::string &path) {
  if(filesystemRoot(path)) return false;
  struct stat st{};
  if(lstat(path.c_str(),&st)!=0) return errno==ENOENT;
  if(S_ISREG(st.st_mode)||S_ISLNK(st.st_mode)) return remove(path.c_str())==0;
  if(!S_ISDIR(st.st_mode)) return false;
  DIR *dir=opendir(path.c_str()); if(!dir) return false;
  bool ok=true; struct dirent *entry;
  while(ok&&(entry=readdir(dir))){
    if(!strcmp(entry->d_name,".")||!strcmp(entry->d_name,"..")) continue;
    ok=removeTreeInternal(join(path,entry->d_name));
  }
  if(closedir(dir)!=0) ok=false;
  return ok&&rmdir(path.c_str())==0;
}

struct TransferState {
  std::atomic<uint64_t> total{0};
  std::atomic<uint64_t> done{0};
  std::string current,error;
  std::vector<unsigned char> buffer=std::vector<unsigned char>(1<<18);
  std::mutex detailMutex;
  std::atomic<bool> cancelled{false};
};

static void setTransferDetail(TransferState &state,const std::string &current,const std::string &error={}) {
  std::lock_guard<std::mutex> lock(state.detailMutex);
  if(!current.empty()) state.current=current;
  if(!error.empty()) state.error=error;
}

static std::string transferError(TransferState &state) {
  std::lock_guard<std::mutex> lock(state.detailMutex);
  return state.error;
}

static bool transferFrame(TransferState &state) {
  if(!beginUiFrame()){ state.cancelled.store(true); return false; }
  SDL_Event event;
  while(pollUiEvent(event)){
    pumpStick(event);
    int tx=0,ty=0;
    touchFeed(event,&tx,&ty);
    if(event.type==SDL_CONTROLLERBUTTONDOWN&&event.cbutton.button==BTN_CANCEL) state.cancelled.store(true);
  }
  std::string current;
  { std::lock_guard<std::mutex> lock(state.detailMutex); current=state.current; }
  const uint64_t done=state.done.load(std::memory_order_relaxed);
  const uint64_t total=state.total.load(std::memory_order_relaxed);
  const uint64_t progress=total?std::min(done,total):0;
  char text[96];
  snprintf(text,sizeof(text),"%d%%  -  %.1f / %.1f MiB",total?(int)(progress*100/total):0,done/1048576.0,total/1048576.0);
  const bool cancelled=state.cancelled.load();
  drawStatus(tr("File transfer"),cancelled?tr("Cancelling..."):current,total?(double)progress/(double)total:0.0,text);
  if(!cancelled) drawFooterHints({{"B","Cancel"}});
  presentUi();
  return !cancelled;
}

static bool measureTree(const std::string &path,TransferState &state) {
  if(state.cancelled.load(std::memory_order_relaxed)) return false;
  struct stat st{};
  if(lstat(path.c_str(),&st)!=0){ setTransferDetail(state,{},"Source is no longer available"); return false; }
  if(S_ISREG(st.st_mode)){ state.total.fetch_add((uint64_t)st.st_size,std::memory_order_relaxed); return true; }
  if(!S_ISDIR(st.st_mode)){ setTransferDetail(state,{},"Unsupported file type"); return false; }
  DIR *dir=opendir(path.c_str()); if(!dir){ setTransferDetail(state,{},"Could not open a source folder"); return false; }
  bool ok=true; struct dirent *entry;
  while(ok&&!state.cancelled.load(std::memory_order_relaxed)&&(entry=readdir(dir))){
    if(!strcmp(entry->d_name,".")||!strcmp(entry->d_name,"..")) continue;
    ok=measureTree(join(path,entry->d_name),state);
  }
  if(closedir(dir)!=0) ok=false;
  return ok;
}

static bool copyFileAtomic(const std::string &source,const std::string &destination,TransferState &state) {
  setTransferDetail(state,fileNameOf(source));
  const std::string partial=destination+".nx-part", backup=destination+".nx-old";
  remove(partial.c_str());
  FILE *input=fopen(source.c_str(),"rb");
  if(!input){ setTransferDetail(state,{},"Could not open the source file"); return false; }
  FILE *output=fopen(partial.c_str(),"wb");
  if(!output){ fclose(input); setTransferDetail(state,{},"Could not create the destination file"); return false; }
  bool ok=true;
  while(ok&&!state.cancelled.load(std::memory_order_relaxed)){
    size_t count=fread(state.buffer.data(),1,state.buffer.size(),input);
    if(count){
      if(fwrite(state.buffer.data(),1,count,output)!=count){ setTransferDetail(state,{},"Write failed; check free space and permissions"); ok=false; break; }
      state.done.fetch_add(count,std::memory_order_relaxed);
    }
    if(count<state.buffer.size()){
      if(ferror(input)){ setTransferDetail(state,{},"Read failed"); ok=false; }
      break;
    }
  }
  if(state.cancelled.load()) ok=false;
  if(ok&&fflush(output)!=0){ setTransferDetail(state,{},"Could not flush the destination file"); ok=false; }
  if(ok&&fsync(fileno(output))!=0){ setTransferDetail(state,{},"Could not commit the destination file"); ok=false; }
  if(fclose(input)!=0&&ok){ setTransferDetail(state,{},"Could not close the source file"); ok=false; }
  if(fclose(output)!=0&&ok){ setTransferDetail(state,{},"Could not close the destination file"); ok=false; }
  if(!ok||state.cancelled.load()){ remove(partial.c_str()); return false; }
  struct stat destinationStat{}; bool existed=stat(destination.c_str(),&destinationStat)==0;
  if(existed){
    struct stat backupStat{};
    if(lstat(backup.c_str(),&backupStat)==0){ setTransferDetail(state,{},"A previous backup file blocks this operation"); remove(partial.c_str()); return false; }
    if(rename(destination.c_str(),backup.c_str())!=0){ setTransferDetail(state,{},"Could not preserve the existing destination"); remove(partial.c_str()); return false; }
  }
  if(rename(partial.c_str(),destination.c_str())!=0){
    if(existed) rename(backup.c_str(),destination.c_str());
    setTransferDetail(state,{},"Could not finalize the copied file"); remove(partial.c_str()); return false;
  }
  if(existed) remove(backup.c_str());
  return true;
}

static bool copyTree(const std::string &source,const std::string &destination,TransferState &state) {
  struct stat st{};
  if(lstat(source.c_str(),&st)!=0){ setTransferDetail(state,{},"Source is no longer available"); return false; }
  if(S_ISREG(st.st_mode)) return copyFileAtomic(source,destination,state);
  if(!S_ISDIR(st.st_mode)){ setTransferDetail(state,{},"Unsupported file type"); return false; }
  if(mkdir(destination.c_str(),0777)!=0){ setTransferDetail(state,{},"Could not create a destination folder"); return false; }
  DIR *dir=opendir(source.c_str());
  if(!dir){ setTransferDetail(state,{},"Could not open a source folder"); return false; }
  bool ok=true; struct dirent *entry;
  while(ok&&!state.cancelled.load()&&(entry=readdir(dir))){
    if(!strcmp(entry->d_name,".")||!strcmp(entry->d_name,"..")) continue;
    ok=copyTree(join(source,entry->d_name),join(destination,entry->d_name),state);
  }
  if(closedir(dir)!=0&&ok){ setTransferDetail(state,{},"Could not close a source folder"); ok=false; }
  return ok&&!state.cancelled.load();
}

static bool enoughFreeSpace(const std::string &folder,uint64_t bytes) {
  struct statvfs info{};
  if(statvfs(folder.c_str(),&info)!=0||!info.f_frsize) return true;
  return bytes<=static_cast<uint64_t>(info.f_bavail)*info.f_frsize;
}

static bool executePaste(const std::string &folder) {
  if(g_fileClipboard.path.empty()) return false;
  struct stat sourceStat{};
  if(lstat(g_fileClipboard.path.c_str(),&sourceStat)!=0){ modalMessageStatic("Paste failed",{"The copied item is no longer available."}); g_fileClipboard={}; return false; }
  const std::string destination=join(folder,fileNameOf(g_fileClipboard.path));
  if(pathIdentity(destination)==pathIdentity(g_fileClipboard.path) ||
     (S_ISDIR(sourceStat.st_mode)&&pathAtOrBelow(destination,g_fileClipboard.path))){
    modalMessageStatic("Paste failed",{"The destination cannot be inside the source."}); return false;
  }
  struct stat destinationStat{}; bool destinationExists=lstat(destination.c_str(),&destinationStat)==0;
  if(destinationExists&&S_ISDIR(sourceStat.st_mode)){
    modalMessage(tr("Folder already exists"),{tr("Choose another destination or rename the folder first."),destination}); return false;
  }
  if(destinationExists&&!S_ISREG(destinationStat.st_mode)){
    modalMessageStatic("Paste failed",{"The destination is not a regular file."}); return false;
  }
  if(destinationExists&&!confirmBox(tr("Replace existing file?"),{fileNameOf(destination),"",tr("The existing file will be replaced.")},"Replace")) return false;

  bool sameDevice=deviceOf(g_fileClipboard.path)==deviceOf(destination);
  if(g_fileClipboard.move&&sameDevice){
    const std::string backup=destination+".nx-old";
    bool preserved=false;
    if(destinationExists){
      struct stat backupStat{};
      if(lstat(backup.c_str(),&backupStat)==0||rename(destination.c_str(),backup.c_str())!=0){ modalMessageStatic("Move failed",{"Could not preserve the existing destination."}); return false; }
      preserved=true;
    }
    if(rename(g_fileClipboard.path.c_str(),destination.c_str())==0){
      if(preserved) remove(backup.c_str());
      replaceSavedPathPrefix(g_fileClipboard.path,destination);
      g_fileClipboard={}; toastStatic("Move complete"); return true;
    }
    if(preserved) rename(backup.c_str(),destination.c_str());
  }

  TransferState state;
  setTransferDetail(state,tr("Preparing transfer..."));
  bool ok=false;
  std::atomic<bool> complete{false};
  appletSetCpuBoostMode(ApmCpuBoostMode_FastLoad);
  std::thread worker([&](){
    ok=measureTree(g_fileClipboard.path,state);
    if(ok&&!state.cancelled.load()&&!enoughFreeSpace(folder,state.total.load(std::memory_order_relaxed))){
      setTransferDetail(state,{},"The destination does not have enough available space");
      ok=false;
    }
    if(ok&&!state.cancelled.load()){
      setTransferDetail(state,fileNameOf(g_fileClipboard.path));
      ok=copyTree(g_fileClipboard.path,destination,state);
    }
    complete.store(true,std::memory_order_release);
  });
  while(!complete.load(std::memory_order_acquire)){
    transferFrame(state);
    waitForNextUiFrame();
  }
  worker.join();
  appletSetCpuBoostMode(ApmCpuBoostMode_Normal);
  if(!ok&&S_ISDIR(sourceStat.st_mode)) removeTreeInternal(destination);
  if(ok&&g_fileClipboard.move){
    if(removeTreeInternal(g_fileClipboard.path)) replaceSavedPathPrefix(g_fileClipboard.path,destination);
    else { modalMessageStatic("Move incomplete",{"The copy completed, but the original could not be removed completely.","Review both locations before trying again."}); ok=false; }
  }
  if(ok){ g_rescanAfterSettings=true; if(g_fileClipboard.move) g_fileClipboard={}; toastStatic("Transfer complete"); }
  else if(state.cancelled.load()){ toastStatic("Transfer cancelled"); }
  else { std::string error=transferError(state); modalMessage(tr("Transfer failed"),{uiText(error.empty()?"The file transfer could not be completed.":error.c_str())}); }
  return ok;
}

static bool editSmbShare(SwitchStorage::SmbShare &share,bool creating) {
  const SettingsPage open;
  SwitchStorage::SmbShare edited=share;
  constexpr int fieldCount=7,saveRow=7,totalRows=8;
  int sel=0;
  bool done=false,saved=false;
  beginScreenFx();

  auto cleanServer=[&](){
    edited.server=trim(edited.server);
    if(edited.server.rfind("smb://",0)==0) edited.server.erase(0,6);
    while(!edited.server.empty()&&edited.server.back()=='/') edited.server.pop_back();
  };
  auto cleanShare=[&](){
    std::string combined=trim(edited.share);
    if(!edited.path.empty()) combined+="/"+edited.path;
    std::replace(combined.begin(),combined.end(),'\\','/');
    while(!combined.empty()&&combined.front()=='/') combined.erase(combined.begin());
    while(!combined.empty()&&combined.back()=='/') combined.pop_back();
    std::string normalized; bool slash=false;
    for(char value:combined){
      if(value=='/'){ if(slash) continue; slash=true; }
      else slash=false;
      normalized+=value;
    }
    size_t separator=normalized.find('/');
    edited.share=trim(normalized.substr(0,separator));
    edited.path=separator==std::string::npos?std::string{}:trim(normalized.substr(separator+1));
  };
  auto sharedFolder=[&](){ return edited.path.empty()?edited.share:edited.share+"/"+edited.path; };
  auto validate=[&](){
    edited.name=trim(edited.name); cleanServer(); cleanShare();
    if(edited.name.empty()){ modalMessageStatic("Display name required",{"Enter a name used to identify this share in Drastic DS."}); return false; }
    if(edited.server.empty()||edited.server.find('/')!=std::string::npos||edited.server.find('\\')!=std::string::npos){
      modalMessageStatic("Invalid SMB server",{"Enter only a host name or IP address.","Example: 192.168.1.20"}); return false;
    }
    bool invalidPath=edited.share.empty()||edited.share.find(':')!=std::string::npos;
    size_t start=0;
    while(!invalidPath&&start<=edited.path.size()){
      size_t slash=edited.path.find('/',start);
      std::string component=trim(edited.path.substr(start,slash==std::string::npos?std::string::npos:slash-start));
      if((component.empty()&&!edited.path.empty())||component=="."||component==".."||component.find(':')!=std::string::npos) invalidPath=true;
      if(slash==std::string::npos) break;
      start=slash+1;
    }
    if(invalidPath){
      modalMessageStatic("Invalid SMB share",{"Enter a share name, optionally followed by folders.","Do not include a drive letter or smb:// prefix."}); return false;
    }
    return true;
  };
  auto editField=[&](int index){
    char value[256]; bool accepted=false;
    if(index==0) accepted=promptTextMode(tr("SMB display name"),edited.name.c_str(),value,sizeof(value),false,false,
      "Friendly name shown in the Drastic DS file browser.","Example: Living room NAS");
    else if(index==1) accepted=promptTextMode(tr("Server or IP address"),edited.server.c_str(),value,sizeof(value),false,false,
      "Enter the network host only. Do not include smb:// or a folder.","Example: 192.168.1.20 or NAS.local");
    else if(index==2){ std::string folder=sharedFolder(); accepted=promptTextMode(tr("Shared folder"),folder.c_str(),value,sizeof(value),false,false,
      "Enter the share and an optional folder path inside it.","Nested folders are supported."); }
    else if(index==3) accepted=promptTextMode(tr("Username"),edited.user.c_str(),value,sizeof(value),false,true,
      "Account used by the SMB server. Leave blank for guest access.","Leave blank for guest");
    else if(index==4) accepted=promptTextMode(tr("Password"),edited.password.c_str(),value,sizeof(value),true,true,
      "Password for the SMB account. It is stored in launcher.ini.","Leave blank when no password is required");
    else if(index==5) accepted=promptTextMode(tr("Workgroup"),edited.domain.c_str(),value,sizeof(value),false,true,
      "Usually optional on a home network.","Example: WORKGROUP, or leave blank");
    if(!accepted) return;
    if(index==0) edited.name=value;
    else if(index==1){ edited.server=value; cleanServer(); }
    else if(index==2){ edited.share=value; edited.path.clear(); cleanShare(); }
    else if(index==3) edited.user=value;
    else if(index==4) edited.password=value;
    else if(index==5) edited.domain=value;
    beginScreenFx();
  };
  auto activate=[&](){
    if(sel<6) editField(sel);
    else if(sel==6) edited.autoMount=!edited.autoMount;
    else if(validate()){
      if(creating){
        std::unordered_set<std::string> ids;
        for(const auto &existing:loadSmbSharesFromStore()) ids.insert(existing.id);
        uint64_t seed=armGetSystemTick();
        do { char id[17]; snprintf(id,sizeof(id),"%08llx",(unsigned long long)(seed&0xffffffffULL)); edited.id=id; seed=seed*6364136223846793005ULL+1; } while(ids.count(edited.id));
      }
      share=std::move(edited); saved=true; done=true;
    }
  };

  static const char *labels[totalRows]={"Display name","Server / IP address","Shared folder","Username","Password",
                                        "Workgroup","Connect at startup",""};
  const auto row=[&](int index){
    const std::string values[fieldCount-1]={
      edited.name.empty()?uiText("Not set"):edited.name,
      edited.server.empty()?uiText("Not set"):edited.server,
      edited.share.empty()?uiText("Not set"):sharedFolder(),
      edited.user.empty()?uiText("Guest"):edited.user,
      edited.password.empty()?uiText("Not set"):std::string(std::min<size_t>(16,edited.password.size()),'*'),
      edited.domain.empty()?uiText("Optional"):edited.domain
    };
    ui::Row item;
    item.label=tr(index==saveRow?(creating?"Connect and save":"Save changes"):labels[index]);
    if(index==saveRow) item.icon=ui::Icon::Check;
    else if(index==fieldCount-1){ item.kind=ui::Row::Toggle; item.on=edited.autoMount; }
    else { item.kind=ui::Row::Opens; item.value=values[index]; }
    return item;
  };
  ui::List list;
  const PageScope page([&]{
    const SDL_FRect panel=drawPageFrame(uiText(creating?"Add SMB network share":"Edit SMB network share"),edited.name);
    list.Layout(panel,totalRows,{{0,""},{saveRow,""}});
    drawRows(list,sel,row);
    static const char *help[totalRows]={
      "A friendly name shown only in Drastic DS.","The host name or IP of your SMB server.","The share name and optional folder path.",
      "Leave blank when the share allows guests.","The password for the selected account.","Usually optional on home networks.",
      "Reconnect this share when the launcher opens.","Validate the fields and connect to the share."
    };
    const SDL_FRect &rows=list.PanelRect();
    ui::Line({rows.x+30,rows.y+rows.h+14,rows.w-60,30},tr(help[sel]),18,ui::SOFT,-1,true);
    const std::string address="smb://"+(edited.server.empty()?std::string("server"):edited.server)+"/"+
                              (edited.share.empty()?std::string("share"):sharedFolder());
    ui::Line({rows.x+30,rows.y+rows.h+44,rows.w-60,30},address,18,ui::BLUE,-1,true);
  });
  while(!done){
    if(!beginUiFrame()||railLeaving()) break;
    SDL_Event event; navRepeat();
    while(!done&&pollUiEvent(event)){
      const RowInput input=rowInput(event,list,totalRows,sel,row);
      if(input.kind==RowInput::Back) done=true;
      else if(input.kind==RowInput::Choose) activate();
    }
    g_page();
    drawPageHints({{"A",sel==saveRow?"Save":sel==fieldCount-1?"Change":"Edit"},{"B","Cancel"}});
    drawFadeIn(); presentUi(); waitForNextUiFrame();
  }
  return saved;
}

// Connects to a share, with a message if that fails.
static bool connectSmbShare(const SwitchStorage::SmbShare &share) {
  std::atomic_bool cancel{false};
  std::string error;
  bool connected=false;
  runBusyTask("Connecting SMB share",share.name,[&]{ connected=SwitchStorage::MountSmb(share,&error,&cancel); },&cancel);
  if(!connected&&!cancel.load()) modalMessage(tr("SMB connection failed"),{share.name,error});
  return connected;
}

static void networkSharesScreen() {
  const SettingsPage open;
  int sel=0;
  auto shares=loadSmbSharesFromStore();
  const auto row=[&](int index){
    ui::Row item;
    if(index==0){ item.label=tr("Add SMB share"); item.icon=ui::Icon::Plus; return item; }
    const auto &share=shares[index-1];
    const bool mounted=SwitchStorage::IsSmbMounted(share.id);
    item.label=share.name+"  -  smb://"+share.server+"/"+share.share+(share.path.empty()?std::string{}:"/"+share.path);
    item.icon=ui::Icon::Network;
    item.kind=ui::Row::Opens;
    item.value=tr(mounted?"Connected":share.autoMount?"Disconnected - auto":"Disconnected");
    if(mounted) item.valueColor=ui::GOOD;
    return item;
  };
  ui::List list;
  const PageScope page([&]{
    const SDL_FRect panel=drawPageFrame(uiText("SMB network shares"),{},
        std::to_string(shares.size())+" "+tr(shares.size()==1?"saved share":"saved shares"));
    list.Layout(panel,1+(int)shares.size(),{{0,""},{1,""}},g_rail!=nullptr);
    drawRows(list,sel,row);
  });
  for(;;){
    if(!beginUiFrame()||railLeaving()) return;
    SDL_Event event; navRepeat();
    bool rebuild=false;
    while(!rebuild&&pollUiEvent(event)){
      const RowInput input=rowInput(event,list,1+(int)shares.size(),sel,row);
      if(input.kind==RowInput::Back) return;
      if(input.kind!=RowInput::Choose) continue;
      if(sel==0){
        if(shares.size()>=8){ toastStatic("Maximum of 8 SMB shares"); continue; }
        SwitchStorage::SmbShare share;
        if(editSmbShare(share,true)){
          shares.push_back(share); saveSmbShares(shares);
          connectSmbShare(share);
          sel=(int)shares.size(); rebuild=true;
        }
        continue;
      }
      auto &share=shares[sel-1]; const bool mounted=SwitchStorage::IsSmbMounted(share.id);
      const char *actions[]={mounted?"Disconnect":"Connect","Edit","Toggle connect at startup","Remove"};
      const int action=dropdown(list.RowRect(sel),actions,4,-1,true);
      if(action==0){
        if(mounted) SwitchStorage::UnmountSmb(share.id);
        else connectSmbShare(share);
        rebuild=true;
      } else if(action==1){
        SwitchStorage::SmbShare edited=share;
        if(editSmbShare(edited,false)){
          const bool reconnect=mounted||edited.autoMount;
          SwitchStorage::UnmountSmb(share.id); share=std::move(edited); saveSmbShares(shares);
          if(reconnect) connectSmbShare(share);
          rebuild=true;
        }
      } else if(action==2){ share.autoMount=!share.autoMount; saveSmbShares(shares); rebuild=true; }
      else if(action==3&&confirmBox(tr("Remove SMB share?"),{share.name,"",tr("Saved folders on this share will also be removed.")},"Remove")){
        const std::string root=SwitchStorage::SmbRootPath(share.id); SwitchStorage::UnmountSmb(share.id);
        shares.erase(shares.begin()+sel-1); saveSmbShares(shares); removeSavedPathsBelow(root);
        sel=std::max(0,sel-1); rebuild=true;
      }
    }
    if(rebuild){ shares=loadSmbSharesFromStore(); sel=std::clamp(sel,0,(int)shares.size()); }
    g_page();
    drawPageHints({{"A","Select"},{"B","Back"}});
    drawFadeIn(); presentUi(); waitForNextUiFrame();
  }
}

enum class BrowserMode { SelectFolder, SelectImage, Manage };
enum class BrowserItemKind { Use, Up, Paste, Favorite, Directory, File, Location, Smb, ManageSmb };
struct BrowserItem {
  std::string label,path;
  BrowserItemKind kind=BrowserItemKind::File;
  bool directory=false;
  std::string value;
};

static bool ensurePathMounted(const std::string &path) {
  for(const auto &share:loadSmbSharesFromStore())
    if(pathAtOrBelow(path,SwitchStorage::SmbRootPath(share.id)))
      return SwitchStorage::IsSmbMounted(share.id)||connectSmbShare(share);
  return true;
}

static bool isUsbStoragePath(const std::string &path) {
  size_t colon=path.find(':');
  if(colon<4) return false;
  if(tolower((unsigned char)path[0])!='u'||tolower((unsigned char)path[1])!='m'||tolower((unsigned char)path[2])!='s') return false;
  for(size_t index=3;index<colon;index++) if(!isdigit((unsigned char)path[index])) return false;
  return true;
}

static bool isConfiguredSmbStoragePath(
    const std::string &path,const std::vector<SwitchStorage::SmbShare> &shares) {
  return std::any_of(shares.begin(),shares.end(),[&](const auto &share){
    const std::string root=SwitchStorage::SmbRootPath(share.id);
    return !root.empty()&&pathAtOrBelow(path,root);
  });
}

static std::string usbIdForPath(const std::string &path){
  for(const auto &location:SwitchStorage::ListUsbLocations())
    if(pathAtOrBelow(path,normalizeLocationPath(location.path)))return location.id;
  return {};
}

static bool hasConfiguredUsbSource(const std::vector<std::string> &paths) {
  return std::any_of(paths.begin(),paths.end(),[](const std::string &path){
    return isUsbStoragePath(path)||path.rfind(UNAVAILABLE_USB_PREFIX,0)==0;
  });
}

static void removeUnavailableUsbGames(const std::unordered_set<std::string> &connectedIds){
  g_games.erase(std::remove_if(g_games.begin(),g_games.end(),[&](Game &game){
    if(game.sourceStableId.empty()||connectedIds.count(game.sourceStableId))return false;
    releaseGameArtwork(game);
    return true;
  }),g_games.end());
  applySort();
}

static bool refreshConfiguredUsbSources(std::vector<std::string> &paths) {
  if(!hasConfiguredUsbSource(paths)) return false;
  const auto locations=SwitchStorage::ListUsbLocations();
  std::unordered_map<std::string,std::string> roots;
  for(const auto &location:locations)roots[location.id]=normalizeLocationPath(location.path);
  bool changed=false;
  for(auto &path:paths){
    std::string stableId,relative;
    if(decodeUnavailableUsbSource(path,&stableId,&relative)){
      const auto root=roots.find(stableId);
      if(root!=roots.end()){
        path=normalizeLocationPath(root->second+relative);
        changed=true;
      }
      continue;
    }
    if(!isUsbStoragePath(path)) continue;
    // A mutable umsN: path is accepted only while it is currently backed by a
    // known volume.  Never search every disk for a coincidentally matching
    // directory: an alias can be reused immediately after unplug/replug.
    bool bound=false;
    for(const auto &location:locations){
      const std::string root=normalizeLocationPath(location.path);
      if(pathAtOrBelow(path,root)){bound=true;break;}
    }
    if(!bound)continue;
  }
  if(changed){ saveGameSources(paths); storeSave(g_global,LAUNCHER_INI); }
  return changed;
}

static void renderUsbForwarderWait() {
  SDL_SetRenderDrawColor(g_ren,0,0,0,255);
  SDL_RenderClear(g_ren);
  SDL_RenderPresent(g_ren);
}

static void ensureSavedPathMountedAtStartup(const std::string &path) {
  auto shares=loadSmbSharesFromStore();
  bool changed=false;
  for(auto &share:shares){
    if(pathAtOrBelow(path,SwitchStorage::SmbRootPath(share.id))&&!share.autoMount){
      share.autoMount=true;
      changed=true;
    }
  }
  if(changed) saveSmbShares(shares);
}

static std::vector<BrowserItem> browserItems(const std::string &current,BrowserMode mode,bool &opened) {
  std::vector<BrowserItem> items; opened=true;
  if(current.empty()){
    SwitchStorage::InitializeUsb();
    items.push_back({uiText("SD card"),"sdmc:/",BrowserItemKind::Location,true,""});
    for(const auto &usb:SwitchStorage::ListUsbLocations()) items.push_back({usb.label,usb.path,BrowserItemKind::Location,true,"USB"});
    for(const auto &share:loadSmbSharesFromStore())
      items.push_back({share.name.empty()?share.share:share.name,SwitchStorage::SmbBrowsePath(share),BrowserItemKind::Smb,true,
                       uiText(SwitchStorage::IsSmbMounted(share.id)?"Connected":"Disconnected")});
    for(const auto &favorite:loadFavoriteFolders()) items.push_back({favorite,favorite,BrowserItemKind::Location,true,uiText("Pinned")});
    items.push_back({uiText("SMB network shares"),"",BrowserItemKind::ManageSmb,true,""});
    return items;
  }
  if(mode==BrowserMode::SelectFolder) items.push_back({uiText("Use this folder"),current,BrowserItemKind::Use,true,current});
  if(mode==BrowserMode::Manage&&!g_fileClipboard.path.empty())
    items.push_back({uiText("Paste here"),current,BrowserItemKind::Paste,true,
                     uiText(g_fileClipboard.move?"Move":"Copy")+" "+fileNameOf(g_fileClipboard.path)});
  if(mode==BrowserMode::Manage){
    auto favorites=loadFavoriteFolders();
    bool pinned=std::any_of(favorites.begin(),favorites.end(),[&](const std::string &path){ return pathIdentity(path)==pathIdentity(current); });
    items.push_back({uiText(pinned?"Unpin folder":"Pin folder"),current,BrowserItemKind::Favorite,true,""});
  }
  items.push_back({uiText("Parent folder"),parentFolder(current),BrowserItemKind::Up,true,""});
  DIR *dir=opendir(current.c_str());
  if(!dir){ opened=false; return items; }
  std::vector<BrowserItem> entries; struct dirent *entry;
  while((entry=readdir(dir))){
    if(!strcmp(entry->d_name,".")||!strcmp(entry->d_name,"..")) continue;
    std::string path=join(current,entry->d_name); bool directory=entry->d_type==DT_DIR;
    if(entry->d_type==DT_UNKNOWN){ struct stat st{}; if(stat(path.c_str(),&st)!=0) continue; directory=S_ISDIR(st.st_mode); }
    if(!directory&&mode==BrowserMode::SelectFolder) continue;
    if(!directory&&mode==BrowserMode::SelectImage){
      const size_t dot=path.find_last_of('.');std::string extension=dot==std::string::npos?std::string{}:path.substr(dot);
      std::transform(extension.begin(),extension.end(),extension.begin(),[](unsigned char value){return (char)std::tolower(value);});
      if(extension!=".png"&&extension!=".jpg"&&extension!=".jpeg"&&extension!=".webp"&&extension!=".bmp")continue;
    }
    entries.push_back({std::string(entry->d_name)+(directory?"/":""),path,directory?BrowserItemKind::Directory:BrowserItemKind::File,directory,""});
  }
  closedir(dir);
  std::sort(entries.begin(),entries.end(),[](const BrowserItem &left,const BrowserItem &right){
    if(left.directory!=right.directory) return left.directory>right.directory;
    return strcasecmp(left.label.c_str(),right.label.c_str())<0;
  });
  items.insert(items.end(),std::make_move_iterator(entries.begin()),std::make_move_iterator(entries.end()));
  return items;
}

static bool toggleFavorite(const std::string &path) {
  auto favorites=loadFavoriteFolders(); std::string identity=pathIdentity(path);
  auto iterator=std::find_if(favorites.begin(),favorites.end(),[&](const std::string &entry){ return pathIdentity(entry)==identity; });
  bool pinned=iterator==favorites.end();
  if(pinned){
    if(favorites.size()>=24){ toastStatic("Maximum of 24 pinned folders"); return false; }
    ensureSavedPathMountedAtStartup(path);
    favorites.push_back(normalizeLocationPath(path));
  }
  else favorites.erase(iterator);
  saveFavoriteFolders(favorites); toastStatic(pinned?"Folder pinned":"Folder unpinned"); return true;
}

static bool browserActions(const BrowserItem &item,BrowserMode mode,const SDL_FRect &row) {
  if(item.kind!=BrowserItemKind::Directory&&item.kind!=BrowserItemKind::File&&item.kind!=BrowserItemKind::Use) return false;
  std::vector<std::string> labels;
  if(mode==BrowserMode::Manage){ labels={"Copy","Move","Rename"}; }
  bool canPin=item.directory;
  bool pinned=false;
  if(canPin){
    auto favorites=loadFavoriteFolders();
    pinned=std::any_of(favorites.begin(),favorites.end(),[&](const std::string &path){ return pathIdentity(path)==pathIdentity(item.path); });
    labels.push_back(pinned?"Unpin folder":"Pin folder");
  }
  if(labels.empty()) return false;
  std::vector<const char*> choices; for(const auto &label:labels) choices.push_back(label.c_str());
  int action=dropdown(row,choices.data(),(int)choices.size(),-1,true);
  if(action<0) return false;
  if(mode==BrowserMode::Manage&&action==0){ g_fileClipboard={item.path,false}; toastStatic("Copied to clipboard"); return false; }
  if(mode==BrowserMode::Manage&&action==1){ g_fileClipboard={item.path,true}; toastStatic("Move queued"); return false; }
  if(mode==BrowserMode::Manage&&action==2){
    char name[256]; std::string oldName=fileNameOf(item.path);
    if(!promptText(tr("Rename"),oldName.c_str(),name,sizeof(name))) return false;
    std::string newName=trim(name);
    if(!validEntryName(newName)){ modalMessageStatic("Invalid name",{"Names cannot contain /, \\, :, or control characters."}); return false; }
    std::string destination=join(parentFolder(item.path),newName); struct stat st{};
    if(lstat(destination.c_str(),&st)==0){ modalMessageStatic("Rename failed",{"An item with that name already exists."}); return false; }
    if(rename(item.path.c_str(),destination.c_str())!=0){ modalMessage(tr("Rename failed"),{strerror(errno)}); return false; }
    replaceSavedPathPrefix(item.path,destination); toastStatic("Renamed"); return true;
  }
  if(canPin) return toggleFavorite(item.path);
  return false;
}

// What X and A can do with a row, for the hints.
static bool browserActionsAvailable(const BrowserItem &item,BrowserMode mode) {
  if(item.kind!=BrowserItemKind::Directory&&item.kind!=BrowserItemKind::File&&
     item.kind!=BrowserItemKind::Use) return false;
  return mode==BrowserMode::Manage||item.directory;
}
static const char *browserConfirmHint(const BrowserItem &item,BrowserMode mode) {
  switch(item.kind){
    case BrowserItemKind::Directory: case BrowserItemKind::Location:
    case BrowserItemKind::Smb:       case BrowserItemKind::Up:
    case BrowserItemKind::ManageSmb: return "Open";
    case BrowserItemKind::Use:       case BrowserItemKind::Paste:
    case BrowserItemKind::Favorite:  return "Select";
    case BrowserItemKind::File:      return mode==BrowserMode::SelectImage?"Select":nullptr;
  }
  return nullptr;
}

static ui::Icon browserIcon(const BrowserItem &item) {
  switch(item.kind){
    case BrowserItemKind::Use: return ui::Icon::Check;
    case BrowserItemKind::Up: return ui::Icon::Back;
    case BrowserItemKind::Paste: return ui::Icon::File;
    case BrowserItemKind::Favorite: return ui::Icon::Star;
    case BrowserItemKind::Directory: return ui::Icon::Folder;
    case BrowserItemKind::Smb: case BrowserItemKind::ManageSmb: return ui::Icon::Network;
    case BrowserItemKind::Location:
      return !filesystemRoot(item.path)?ui::Icon::Star:isUsbStoragePath(item.path)?ui::Icon::Usb:ui::Icon::Card;
    case BrowserItemKind::File: break;
  }
  return ui::Icon::File;
}

static std::string runFileBrowser(const std::string &start,BrowserMode mode) {
  const SettingsPage open;
  std::string current=normalizeLocationPath(start);
  if(!current.empty()&&!ensurePathMounted(current)) current.clear();
  int sel=0;
  std::vector<BrowserItem> items;
  const auto row=[&](int index){
    const BrowserItem &item=items[index];
    ui::Row result;
    result.label=item.label;
    result.value=item.value;
    result.icon=browserIcon(item);
    if(item.kind==BrowserItemKind::Directory||item.kind==BrowserItemKind::Location||
       item.kind==BrowserItemKind::Smb||item.kind==BrowserItemKind::ManageSmb) result.kind=ui::Row::Opens;
    return result;
  };
  ui::List list;
  const PageScope page([&]{
    const char *title=mode==BrowserMode::Manage?"File manager":mode==BrowserMode::SelectImage?"Select local image":"Select game folder";
    const SDL_FRect panel=drawPageFrame(uiText(title),{},current.empty()?uiText("Locations"):current);
    const auto entry=std::find_if(items.begin(),items.end(),[](const BrowserItem &item){
      return item.kind==BrowserItemKind::Directory||item.kind==BrowserItemKind::File; });
    std::vector<ui::List::Group> groups{{0,""}};
    if(!current.empty()&&entry!=items.end()&&entry!=items.begin()) groups.push_back({(int)(entry-items.begin()),""});
    list.Layout(panel,(int)items.size(),groups,true);
    drawRows(list,sel,row);
  });
  for(;;){
    bool opened=false; items=browserItems(current,mode,opened);
    if(!opened){ modalMessage(tr("Folder unavailable"),{current,"",tr("The device may be disconnected.")}); current.clear(); sel=0; continue; }
    const int n=(int)items.size();
    if(n==0){ current.clear(); continue; }
    sel=std::max(0,std::min(sel,n-1));
    list.Reset();
    bool rebuild=false;
    while(!rebuild){
      if(!beginUiFrame()||railLeaving()) return {};
      SDL_Event event; navRepeat();
      while(!rebuild&&pollUiEvent(event)){
        const RowInput input=rowInput(event,list,n,sel,row);
        if(railLeaving()) return {};
        if(input.kind==RowInput::Back){ if(current.empty()) return {}; current=parentFolder(current); sel=0; rebuild=true; }
        else if(input.kind==RowInput::Button&&input.value==BTN_X){ if(browserActions(items[sel],mode,list.RowRect(sel))) rebuild=true; }
        else if(input.kind==RowInput::Button&&input.value==BTN_Y&&mode==BrowserMode::Manage&&!current.empty()&&!g_fileClipboard.path.empty()){
          executePaste(current); rebuild=true;
        }
        else if(input.kind==RowInput::Button&&input.value==SDL_CONTROLLER_BUTTON_START&&mode==BrowserMode::Manage){
          const std::string target=current.empty()?items[sel].path:current;
          const std::string usbId=usbIdForPath(target);
          if(!usbId.empty()&&confirmBox(tr("Safely eject USB drive?"),{target,tr("Close any game or transfer using this drive first.")})){
            // A scan can own an open devoptab handle under this volume. Cancel
            // and join it before unmount, then let the main library reconcile
            // configured sources when returning from the file manager.
            stopGameScan();
            std::string error;if(SwitchStorage::SafelyEjectUsb(usbId,&error)){g_rescanAfterSettings=true;current.clear();sel=0;rebuild=true;toast(tr("USB drive ejected safely"));}
            else modalMessage(tr("USB eject failed"),{error});
          }
        }
        else if(input.kind==RowInput::Choose){
          const BrowserItem item=items[sel];
          if(item.kind==BrowserItemKind::Use) return item.path;
          if(item.kind==BrowserItemKind::Paste){ executePaste(current); rebuild=true; }
          else if(item.kind==BrowserItemKind::Favorite){ toggleFavorite(current); rebuild=true; }
          else if(item.kind==BrowserItemKind::Up){ current=item.path; sel=0; rebuild=true; }
          else if(item.kind==BrowserItemKind::ManageSmb){ networkSharesScreen(); sel=0; rebuild=true; }
          else if(item.kind==BrowserItemKind::Directory){ current=item.path; sel=0; rebuild=true; }
          else if(item.kind==BrowserItemKind::File&&mode==BrowserMode::SelectImage) return item.path;
          else if(item.kind==BrowserItemKind::Location||item.kind==BrowserItemKind::Smb){
            if(ensurePathMounted(item.path)){
              if(DIR *test=opendir(item.path.c_str())){ closedir(test); current=item.path; sel=0; rebuild=true; }
              else modalMessage(tr("Location unavailable"),{item.path});
            }
          }
        }
      }
      if(rebuild) break;
      g_page();
      // Every hint here depends on the selected row or on the browser's state:
      // "Actions" needs a real entry, "Paste" needs a loaded clipboard and a
      // directory that can receive it, and "Eject USB" needs the selection to
      // sit on removable storage.
      const BrowserItem &selected=items[sel];
      std::vector<FootItem> hints;
      if(const char *confirm=browserConfirmHint(selected,mode)) hints.push_back({"A",confirm});
      if(browserActionsAvailable(selected,mode)) hints.push_back({"X",mode==BrowserMode::Manage?"Actions":"Pin"});
      if(mode==BrowserMode::Manage&&!current.empty()&&!g_fileClipboard.path.empty()) hints.push_back({"Y","Paste"});
      if(mode==BrowserMode::Manage&&isUsbStoragePath(current.empty()?selected.path:current)) hints.push_back({"+","Eject USB"});
      hints.push_back({"B","Back"});
      drawPageHints(hints);
      presentUi(); waitForNextUiFrame();
    }
  }
}

static std::string browseFolder(const std::string &start) {
  return runFileBrowser(start,BrowserMode::SelectFolder);
}

static std::string browseCoverImage(const std::string &start) {
  return runFileBrowser(start,BrowserMode::SelectImage);
}

static const Choice BACKGROUND_STYLES[] = {
  {"None", ""}, {"PocketArch - White", "builtin:white"},
  {"PocketArch - Coral pink", "builtin:pink"},
  {"PocketArch - Enamel navy", "builtin:navy"},
  {"PocketArch - Black", "builtin:black"},
};

static std::string backgroundValue(const char *value) {
  for(const auto &style:BACKGROUND_STYLES)
    if(!strcmp(value,style.val)) return style.label;
  return fileNameOf(value);
}

static bool runCoverImportTask(const char *title,const std::string &detail,
                               const std::function<void(const std::atomic_bool&)> &task);

using BackgroundSurface=std::unique_ptr<SDL_Surface,decltype(&SDL_FreeSurface)>;
static BackgroundSurface loadBackgroundImage(const std::string &path,std::string &error) {
  char reason[192]={0};
  BackgroundSurface image{drastic_background_image_load(path.c_str(),reason,sizeof(reason)),SDL_FreeSurface};
  if(!image)error=reason;
  return image;
}

static bool backgroundFingerprint(const std::string &path,uint64_t &hash) {
  FILE *file=fopen(path.c_str(),"rb"); if(!file) return false;
  unsigned char bytes[16384]; size_t count,total=0;
  hash=14695981039346656037ULL;
  while((count=fread(bytes,1,sizeof(bytes),file))!=0){
    total+=count; if(total>32u*1024*1024){fclose(file);return false;}
    for(size_t i=0;i<count;i++){hash^=bytes[i];hash*=1099511628211ULL;}
  }
  const bool ok=total && !ferror(file); fclose(file); return ok;
}

static bool prepareBackground(Store &settings,std::string &error,bool cachedOnly=false) {
  storeRemove(settings,"Wrapper/BackgroundCache");
  const std::string path=storeGet(settings,"Wrapper/Background","");
  for(const auto &style:BACKGROUND_STYLES) if(path==style.val) return true;
  const std::string directory=std::string(CACHE_DIR)+"/backgrounds";
  char destination[1024],reason[192]={0};
  if(cachedOnly){
    if(!drastic_background_find_prepared(path.c_str(),directory.c_str(),destination,sizeof(destination)))return false;
    storeSet(settings,"Wrapper/BackgroundCache",toEmu(destination).c_str());return true;
  }
  mkdir(CACHE_DIR,0777);
  if(!drastic_background_prepare_image(path.c_str(),directory.c_str(),destination,sizeof(destination),reason,sizeof(reason))){
    error=reason;return false;
  }
  storeSet(settings,"Wrapper/BackgroundCache",toEmu(destination).c_str());
  return true;
}

static bool importBackground(const std::string &selected,std::string &destination,
                              std::string &error,const std::atomic_bool &cancel) {
  uint64_t hash;
  if(!backgroundFingerprint(selected,hash)){
    error="Background image is missing or exceeds 32 MiB.";return false;
  }
  auto image=loadBackgroundImage(selected,error); if(!image || cancel.load()) return false;
  mkdir(BACKGROUNDS_DIR,0777);
  const std::string directory=std::string(BACKGROUNDS_DIR)+"/User";
  mkdir(directory.c_str(),0777);
  char suffix[32];snprintf(suffix,sizeof(suffix),"-%016llx.png",(unsigned long long)hash);
  destination=directory+"/"+sanitize(fileNameOf(selected)).substr(0,80)+suffix;
  const std::string temporary=destination+".tmp";
  if(!recoverAtomicFile(destination) || IMG_SavePNG(image.get(),temporary.c_str())!=0){
    remove(temporary.c_str());error="Could not save the background image.";return false;
  }
  FILE *file=fopen(temporary.c_str(),"rb+");
  bool ok=file!=nullptr;
  if(file){if(fsync(fileno(file))!=0)ok=false;if(fclose(file)!=0)ok=false;}
  if(cancel.load() || !ok || !replaceAtomic(destination,temporary)){
    remove(temporary.c_str());error="Could not save the background image.";return false;
  }
  DrasticRuntimeConfig preset{};
  if(drastic_background_apply_layout(&preset,selected.c_str())){
    char text[256];const auto &a=preset.custom_screens[0],&b=preset.custom_screens[1];
    snprintf(text,sizeof(text),"NXBGLAYOUT2 %d\n%.9g %.9g %.9g %.9g\n%.9g %.9g %.9g %.9g\n",
      preset.rotation,a.x,a.y,a.width,a.height,b.x,b.y,b.width,b.height);
    if(!writeAtomicText(destination+".layout",text)){
      error="Could not save the background image.";return false;
    }
  }
  return true;
}

static void scanBackgrounds(const std::string &directory,int,std::vector<std::string> &paths) {
  std::vector<DrasticBackgroundEntry> entries(512);
  const size_t count=drastic_background_scan(directory.c_str(),entries.data(),entries.size());
  for(size_t i=0;i<count;i++)paths.push_back(entries[i].path);
}

static DrasticBackgroundLoader *g_backgroundPreviewLoader;

// The four sides of a box, from its edges inwards.
static void drawOutline(const SDL_FRect &rect,float thickness,SDL_Color color){
  ui::Fill({rect.x,rect.y,rect.w,thickness},color);
  ui::Fill({rect.x,rect.y+rect.h-thickness,rect.w,thickness},color);
  ui::Fill({rect.x,rect.y+thickness,thickness,rect.h-thickness*2},color);
  ui::Fill({rect.x+rect.w-thickness,rect.y+thickness,thickness,rect.h-thickness*2},color);
}

class BezelPreview {
  std::string selected,problem;
  std::unique_ptr<SDL_Texture,decltype(&SDL_DestroyTexture)> texture{nullptr,SDL_DestroyTexture};
  DrasticRuntimeConfig config{};
  bool loading=false;
public:
  ~BezelPreview(){drastic_background_loader_cancel(g_backgroundPreviewLoader);drastic_background_shutdown();}
  // Whether it has to be drawn again soon.
  bool busy() const { return loading; }
  void draw(const SDL_FRect &area,const std::string &path){
    if(path!=selected || !config.screen_count){
      selected=path;texture.reset();problem.clear();config={};loading=false;
      config.rotation=std::clamp(atoi(iniGet("Wrapper/Rotation","0")),0,3);
      config.screen_gap=std::clamp(atoi(iniGet("Wrapper/ScreenGap","8")),0,128);
      config.integer_scale=!strcmp(iniGet("Wrapper/IntegerScale","false"),"true");
      config.swap_screens=!strcmp(iniGet("Wrapper/SwapScreens","false"),"true");
      config.custom_aspect_lock=!strcmp(iniGet("Wrapper/CustomAspectLock","true"),"true");
      const char *layout=iniGet("Wrapper/Layout","horizontal");
      const char *layouts[]={"vertical","horizontal","top","bottom","hybrid_top","hybrid_bottom","custom"};
      config.layout=DRASTIC_LAYOUT_HORIZONTAL;
      for(int i=0;i<7;i++)if(!strcmp(layout,layouts[i]))config.layout=(DrasticLayoutMode)i;
      const char *keys[2][4]={{"Wrapper/CustomTopX","Wrapper/CustomTopY","Wrapper/CustomTopW","Wrapper/CustomTopH"},
        {"Wrapper/CustomBottomX","Wrapper/CustomBottomY","Wrapper/CustomBottomW","Wrapper/CustomBottomH"}};
      const char *defaults[2][4]={{"0.03","0.20666667","0.44","0.58666667"},{"0.53","0.20666667","0.44","0.58666667"}};
      for(int i=0;i<2;i++){
        float values[4];for(int j=0;j<4;j++){
          values[j]=std::strtof(iniGet(keys[i][j],defaults[i][j]),nullptr);
          if(!std::isfinite(values[j]))values[j]=std::strtof(defaults[i][j],nullptr);
          values[j]=std::clamp(values[j],j<2?0.0f:0.08f,1.0f);
        }
        config.custom_screens[i]={values[0],values[1],std::min(values[2],1.0f-values[0]),
          std::min(values[3],1.0f-values[1]),i,i};
      }
      drastic_config_calculate_layout(&config,1280,720);
      const std::string fit=iniGet("Wrapper/BackgroundFit","contain");
      config.background_fit=fit=="fill"?1:fit=="stretch"?2:0;
      if(path!="@import"){
        if(!g_backgroundPreviewLoader)g_backgroundPreviewLoader=drastic_background_loader_create(nullptr);
        if(g_backgroundPreviewLoader){
          drastic_background_loader_request(g_backgroundPreviewLoader,&config,path.c_str());loading=true;
        }else problem="Could not prepare the background image.";
      }else drastic_background_loader_cancel(g_backgroundPreviewLoader);
    }
    if(loading){
      DrasticRuntimeConfig ready{};const DrasticBackgroundImage *image=nullptr;char error[192]={0};
      const int status=drastic_background_loader_poll(g_backgroundPreviewLoader,&ready,&image,error,sizeof(error));
      if(status){
        loading=false;
        if(status>0 && drastic_background_set_cached_image(&ready,image)){
          config=ready;drastic_config_calculate_layout(&config,1280,720);
          const auto *frame=drastic_background_compose(&config,1280,720,nullptr);
          if(frame && frame->pixels){
            texture.reset(SDL_CreateTexture(g_ren,SDL_PIXELFORMAT_ARGB8888,SDL_TEXTUREACCESS_STATIC,frame->width,frame->height));
            if(texture){SDL_UpdateTexture(texture.get(),nullptr,frame->pixels,frame->width*4);SDL_SetTextureBlendMode(texture.get(),SDL_BLENDMODE_NONE);}
          }
        }else problem=*error?error:"Could not prepare the background image.";
        drastic_background_image_release(image);
      }
    }
    const float width=std::min(area.w,(area.h-64)*16/9),height=width*9/16;
    const SDL_FRect display{area.x+(area.w-width)/2,area.y+(area.h-64-height)/2,width,height};
    ui::Fill(display,{0,0,0,255});
    if(texture){
      const float w=config.rotation&1?height:width,h=config.rotation&1?width:height;
      const SDL_FRect dest{display.x+(width-w)/2,display.y+(height-h)/2,w,h};
      SDL_RenderCopyExF(g_ren,texture.get(),nullptr,&dest,config.rotation*90.0,nullptr,SDL_FLIP_NONE);
    }
    if(path!="@import"&&problem.empty()&&!loading)for(int i=0;i<config.screen_count;i++){
      const auto &r=config.screens[i];
      const SDL_FRect screen{display.x+r.x*width/1280,display.y+r.y*height/720,r.width*width/1280,r.height*height/720};
      ui::Fill(screen,r.screen?SDL_Color{25,44,47,255}:SDL_Color{24,35,53,255});
      drawOutline(screen,1,{88,111,129,255});
      const char *name=tr(r.screen?"Touch screen":"Top screen");
      if(ui::TextWidth(name,18)<screen.w-8&&screen.h>30) ui::Line(screen,name,18,ui::INK,0);
    }
    if(path=="@import") ui::Symbol(ui::Icon::Image,display.x+width/2,display.y+height/2,64,ui::SOFT);
    drawOutline(display,1,{255,255,255,40});
    const std::string label=path=="@import"?tr("Import background image..."):
      !problem.empty()?tr("Background image failed"):loading?tr("Preparing background"):tr("Bezel preview");
    ui::Wrapped(area.x,display.y+height+12,area.w,label,18,2,ui::SOFT,0);
  }
};

static void applyBackgroundLayout(const std::string &path) {
  DrasticRuntimeConfig preset{};
  if(!drastic_background_apply_layout(&preset,path.c_str()))return;
  const char *keys[2][4]={{"Wrapper/CustomTopX","Wrapper/CustomTopY","Wrapper/CustomTopW","Wrapper/CustomTopH"},
    {"Wrapper/CustomBottomX","Wrapper/CustomBottomY","Wrapper/CustomBottomW","Wrapper/CustomBottomH"}};
  for(int i=0;i<2;i++){
    const auto &r=preset.custom_screens[i];const float values[]={r.x,r.y,r.width,r.height};
    for(int j=0;j<4;j++){char text[32];snprintf(text,sizeof(text),"%.9g",values[j]);iniSet(keys[i][j],text);}
  }
  iniSet("Wrapper/Layout","custom");iniSet("Wrapper/CustomAspectLock","false");
  char rotation[8];snprintf(rotation,sizeof(rotation),"%d",preset.rotation);
  iniSet("Wrapper/Rotation",rotation);iniSet("Wrapper/BackgroundFit","stretch");
}

// The backgrounds, and what the selected one looks like.
static void chooseBackground(const Opt &option) {
  std::vector<std::string> paths,labels;
  for(const auto &style:BACKGROUND_STYLES){paths.push_back(style.val);labels.push_back(tr(style.label));}
  std::vector<std::string> images;scanBackgrounds(BACKGROUNDS_DIR,0,images);
  std::sort(images.begin(),images.end());
  // The images have the name of their folder above them.
  std::vector<ui::List::Group> groups{{0,""}};
  for(const auto &path:images){
    const std::string folder=parentFolder(path),title=folder.size()>strlen(BACKGROUNDS_DIR)?folder.substr(strlen(BACKGROUNDS_DIR)+1):"";
    if(path==images.front()||title!=groups.back().title) groups.push_back({(int)paths.size(),title});
    const std::string name=fileNameOf(path);
    paths.push_back(path);labels.push_back(name.substr(0,name.find_last_of('.')));
  }
  const int importRow=(int)paths.size(),count=importRow+1;
  groups.push_back({importRow,""});
  labels.push_back(tr("Import background image..."));
  int current=-1;
  const std::string configured=iniGet(option.key,option.def);
  for(int i=0;i<importRow;i++) if(toEmu(paths[i])==toEmu(configured)) current=i;
  int sel=std::max(0,current);

  const SettingsPage open;
  BezelPreview preview;
  ui::List list;
  const auto row=[&](int index){
    ui::Row item;
    item.label=labels[index];
    item.icon=index==importRow?ui::Icon::Plus:index==current?ui::Icon::Check:ui::Icon::Image;
    return item;
  };
  const PageScope page([&]{
    const SDL_FRect panel=drawPageFrame(uiText("Background / bezel"));
    SDL_FRect picture=panel,rows=panel;
    if(g_launcherPortrait){
      picture.h=std::round((panel.w-40)*9/16)+104;
      rows.y+=picture.h+18; rows.h-=picture.h+18;
    } else {
      rows.w=std::round(panel.w*.46f); rows.x=panel.x+panel.w-rows.w;
      picture.w=panel.w-rows.w-18;
    }
    ui::Round(picture,22,ui::TILE);
    preview.draw({picture.x+20,picture.y+20,picture.w-40,picture.h-40},sel<importRow?paths[sel]:"@import");
    list.Layout(rows,count,groups,true);
    drawRows(list,sel,row);
  });
  for(;;){
    if(!beginUiFrame()||railLeaving()) return;
    SDL_Event event; navRepeat();
    while(pollUiEvent(event)){
      const int previous=sel;
      const RowInput input=rowInput(event,list,count,sel,row);
      if(input.kind==RowInput::Back) return;
      // A touch only shows the background; the button or a second touch takes it.
      if(input.kind!=RowInput::Choose||sel!=previous) continue;
      if(sel<importRow){
        iniSet(option.key,paths[sel].c_str());applyBackgroundLayout(paths[sel]);
        return;
      }
      const std::string source=browseCoverImage(BACKGROUNDS_DIR);
      if(railLeaving()) return;
      if(source.empty()) continue;
      std::string path,error;bool ok=false;
      if(!runCoverImportTask("Preparing background",fileNameOf(source),[&](const std::atomic_bool &cancel){
        ok=importBackground(source,path,error,cancel);
      })) continue;
      if(!ok){ modalMessage(tr("Background image failed"),{uiText(error.c_str())}); continue; }
      iniSet(option.key,path.c_str());
      applyBackgroundLayout(path);
      return;
    }
    g_page();
    drawPageHints({{"A","Select"},{"B","Back"}});
    drawFadeIn(); presentUi(); waitForNextUiFrame(true,preview.busy()?SDL_GetTicks()+30:0);
  }
}

static void runFileManager() {
  runFileBrowser({},BrowserMode::Manage);
}

struct CustomShaderInfo {
  std::string name;
  std::string relative;
  int passes=0;
  bool vulkanReady=false;
  bool dekoReady=false;
};

static bool readSmallTextFile(const std::string &path,std::string &text) {
  FILE *file=fopen(path.c_str(),"rb");
  if(!file) return false;
  if(fseek(file,0,SEEK_END)!=0){ fclose(file); return false; }
  long size=ftell(file);
  if(size<0||size>2*1024*1024||fseek(file,0,SEEK_SET)!=0){ fclose(file); return false; }
  text.resize((size_t)size);
  bool ok=!size||fread(text.data(),1,(size_t)size,file)==(size_t)size;
  fclose(file);
  if(!ok||text.find('\0')!=std::string::npos){ text.clear(); return false; }
  return true;
}

static bool spirvFileReady(const std::string &path) {
  FILE *file=fopen(path.c_str(),"rb");
  if(!file) return false;
  unsigned char magic[4]={};
  bool ok=fread(magic,1,sizeof(magic),file)==sizeof(magic)&&
      magic[0]==0x03&&magic[1]==0x02&&magic[2]==0x23&&magic[3]==0x07;
  fclose(file);
  return ok;
}

static bool dekoFileReady(const std::string &path,unsigned stage) {
  FILE *file=fopen(path.c_str(),"rb");
  if(!file) return false;
  bool ok=fseek(file,0,SEEK_END)==0;
  const long length=ok?ftell(file):-1;
  ok=length>=24&&length<=8*1024*1024&&fseek(file,0,SEEK_SET)==0;
  std::vector<unsigned char> data(ok?(size_t)length:0);
  if(ok) ok=fread(data.data(),1,data.size(),file)==data.size();
  fclose(file);
  return ok&&drastic_dksh_valid(data.data(),data.size(),stage);
}

static bool parseCustomShaderInfo(const std::string &absolute,
                                  const std::string &relative,
                                  CustomShaderInfo &info) {
  std::string text;
  if(!readSmallTextFile(absolute,text)) return false;
  size_t options=text.find("<options>");
  size_t optionsEnd=options==std::string::npos?std::string::npos:
      text.find("</options>",options+9);
  if(optionsEnd==std::string::npos) return false;
  std::string body=text.substr(options+9,optionsEnd-options-9);
  size_t cursor=0;
  while(cursor<=body.size()){
    size_t end=body.find('\n',cursor);
    std::string line=trim(body.substr(cursor,end==std::string::npos?
        std::string::npos:end-cursor));
    size_t comment=line.find("//"); if(comment!=std::string::npos) line.erase(comment);
    size_t equals=line.find('=');
    if(equals!=std::string::npos&&trim(line.substr(0,equals))=="name")
      info.name=trim(line.substr(equals+1));
    if(end==std::string::npos) break;
    cursor=end+1;
  }
  if(info.name.empty()||info.name.size()>95) return false;
  cursor=0;
  while((cursor=text.find("<pass>",cursor))!=std::string::npos){ info.passes++; cursor+=6; }
  if(info.passes<1||info.passes>16) return false;
  info.relative=relative;
  info.vulkanReady=true;
  const std::string pack=absolute+".nxvk/pass";
  for(int pass=0;pass<info.passes;pass++){
    const std::string base=pack+std::to_string(pass);
    if(!spirvFileReady(base+".vert.spv")||!spirvFileReady(base+".frag.spv")){
      info.vulkanReady=false;
      break;
    }
  }
  const std::string native=absolute+".nxdk/";
  std::string marker;
  info.dekoReady=readSmallTextFile(native+"pack.info",marker)&&
      marker.find("format=1\n")!=std::string::npos&&
      marker.find("passes="+std::to_string(info.passes)+"\n")!=std::string::npos;
  for(int pass=0;pass<info.passes&&info.dekoReady;pass++){
    const std::string base=native+"pass"+std::to_string(pass);
    info.dekoReady=dekoFileReady(base+".vert.dksh",0)&&
                  dekoFileReady(base+".frag.dksh",4);
  }
  if(g_uiTarget && SDL_GetRenderTarget(g_ren)!=g_uiTarget)
    SDL_SetRenderTarget(g_ren,g_uiTarget);
  return true;
}

static void scanCustomShaderDirectory(const std::string &absolute,
                                      const std::string &relative,int depth,
                                      std::vector<CustomShaderInfo> &shaders) {
  if(depth>8||shaders.size()>=512) return;
  DIR *directory=opendir(absolute.c_str()); if(!directory) return;
  while(dirent *entry=readdir(directory)){
    if(!strcmp(entry->d_name,".")||!strcmp(entry->d_name,"..")) continue;
    std::string name=entry->d_name;
    std::string childAbsolute=absolute+"/"+name;
    std::string childRelative=relative.empty()?name:relative+"/"+name;
    struct stat status{}; if(stat(childAbsolute.c_str(),&status)!=0) continue;
    if(S_ISDIR(status.st_mode)){
      if(name.size()>=5&&(!strcasecmp(name.c_str()+name.size()-5,".nxvk")||
                         !strcasecmp(name.c_str()+name.size()-5,".nxdk"))) continue;
      scanCustomShaderDirectory(childAbsolute,childRelative,depth+1,shaders);
    }else if(S_ISREG(status.st_mode)&&name.size()>=4&&
             !strcasecmp(name.c_str()+name.size()-4,".dfx")){
      CustomShaderInfo shader;
      if(parseCustomShaderInfo(childAbsolute,childRelative,shader))
        shaders.push_back(std::move(shader));
    }
  }
  closedir(directory);
}

static std::vector<CustomShaderInfo> customShaderList() {
  std::vector<CustomShaderInfo> shaders;
  scanCustomShaderDirectory(SHADERS_DIR,{},0,shaders);
  std::sort(shaders.begin(),shaders.end(),[](const auto &left,const auto &right){
    return strcasecmp(left.name.c_str(),right.name.c_str())<0;
  });
  return shaders;
}

static std::string customShaderValue(const char *value) {
  if(!value||!*value) return "(not selected)";
  const char *slash=strrchr(value,'/');
  std::string name=slash?slash+1:value;
  if(name.size()>4&&!strcasecmp(name.c_str()+name.size()-4,".dfx"))
    name.resize(name.size()-4);
  return name;
}

static bool validateCustomShaderSelection(const Store &settings,
                                          const std::string &renderer,
                                          std::string &error) {
  auto value=[&](const char *key,const char *fallback){
    for(const KV &entry:settings.kv) if(entry.k==key) return entry.v.c_str();
    return fallback;
  };
  if(strcmp(value("Wrapper/VideoFilter","nearest"),"custom")) return true;
  const char *selected=value("Wrapper/CustomShader","");
  if(!selected||!*selected){
    error="Select a custom shader in Settings -> Graphics";
    return false;
  }
  std::vector<CustomShaderInfo> shaders=customShaderList();
  for(const CustomShaderInfo &shader:shaders){
    if(shader.relative!=selected) continue;
    if(renderer=="vk"&&!shader.vulkanReady){
      error="Custom shader Vulkan pack is missing";
      return false;
    }
    if(renderer=="deko3d"&&!shader.dekoReady){
      error="Custom shader Deko3D pack is missing";
      return false;
    }
    return true;
  }
  error="Selected custom .dfx is missing or invalid";
  return false;
}

static int choiceIdx(const Opt &o) {
  const char *cur = iniGet(o.key, o.def);
  for (int i=0;i<o.nch;i++) if (!strcmp(o.ch[i].val, cur)) return i;
  return -1;
}
static bool isSwitchOption(const Opt &option) {
  if(option.type!=OT_CHOICE || option.nch!=2 || choiceIdx(option)<0) return false;
  const std::string_view first = option.ch[0].label;
  const std::string_view second = option.ch[1].label;
  return (first=="Off" && second=="On") || (first=="On" && second=="Off");
}


static bool optEnabled(const Opt &o) {
  if(o.key&&!strcmp(o.key,"Wrapper/LowLatency")){
    const char *renderer=iniGet("Wrapper/Renderer","deko3d");
    return !strcmp(renderer,"deko3d")||!strcmp(renderer,"vk");
  }
  if(o.type==OT_STATUS) return true;
  if(o.key && !strncmp(o.key,"Wrapper/LSFG",12) && !lsfgDllInstalled())
    return false;
  if(!o.gateKey) return true;
  const char *value=iniGet(o.gateKey,"");
  /* A leading '=' makes a gate opt-in for one choice; existing gates remain
     enabled for every value except gateOff. */
  return o.gateOff&&o.gateOff[0]=='='
      ? strcmp(value,o.gateOff+1)==0
      : strcmp(value,o.gateOff)!=0;
}

static bool localTimeFromMillis(const char *text, struct tm &result) {
  char *end=nullptr;
  long long millis=std::strtoll(text?text:"",&end,10);
  if(!end||*end||millis<=0) return false;
  time_t seconds=(time_t)(millis/1000);
  return localtime_r(&seconds,&result)!=nullptr;
}

static void optValue(const Opt &o, char *out, int n) {
  out[0]=0;
  if (o.type==OT_CHOICE){ int i=choiceIdx(o); snprintf(out,n,"%s", i>=0?o.ch[i].label:iniGet(o.key,o.def)); }
  else if (o.type==OT_RANGE) snprintf(out,n,"%s", iniGet(o.key,o.def));
  else if (o.type==OT_TEXT){ const char *v=iniGet(o.key,o.def); snprintf(out,n,"%s", (v&&*v)?v:"(auto)"); }
  else if (o.type==OT_HOTKEY){ const char *v=iniGet(o.key,o.def); snprintf(out,n,"%s", (v&&*v)?v:"None"); }
  else if (o.type==OT_STATUS) snprintf(out,n,"%s",lsfgDllInstalled()?"Installed":"Missing");
  else if (o.type==OT_SHADER) snprintf(out,n,"%s",customShaderValue(iniGet(o.key,o.def)).c_str());
  else if (o.type==OT_BACKGROUND) snprintf(out,n,"%s",backgroundValue(iniGet(o.key,o.def)).c_str());
  else if (o.type==OT_DATETIME) {
    struct tm value{};
    if(localTimeFromMillis(iniGet(o.key,o.def),value))
      strftime(out,(size_t)n,"%Y-%m-%d  %H:%M",&value);
    else snprintf(out,n,"Set date and time");
  }
}
static void optAdjust(const Opt &o, int dir) {
  if (!optEnabled(o)) return;
  if (o.type==OT_CHOICE){
    int i=choiceIdx(o); if(i<0)i=0; i=(i+dir+o.nch)%o.nch;
    iniSet(o.key,o.ch[i].val);
    if(!strcmp(o.key,"Drastic/CustomClockEnable") &&
       !strcmp(o.ch[i].val,"true")) {
      iniSet("Drastic/RtcSystemTime","false");
      struct tm unused{};
      if(!localTimeFromMillis(iniGet("Drastic/CustomClock","0"),unused)) {
        char timestamp[32];
        snprintf(timestamp,sizeof(timestamp),"%lld",
                 (long long)time(nullptr)*1000LL);
        iniSet("Drastic/CustomClock",timestamp);
      }
    } else if(!strcmp(o.key,"Drastic/RtcSystemTime") &&
              !strcmp(o.ch[i].val,"true")) {
      iniSet("Drastic/CustomClockEnable","false");
    }
  }
  else if (o.type==OT_RANGE){ int v=atoi(iniGet(o.key,o.def))+dir*o.step; if(v<o.lo)v=o.lo; if(v>o.hi)v=o.hi; char b[24]; snprintf(b,sizeof(b),"%d",v); iniSet(o.key,b); }
}

static bool canResetOption(const Opt &o) {
  return o.key && o.def &&
         (o.type==OT_CHOICE || o.type==OT_RANGE ||
          o.type==OT_TEXT || o.type==OT_HOTKEY ||
          o.type==OT_SHADER || o.type==OT_BACKGROUND || o.type==OT_DATETIME);
}
// What A does with an option, if anything.
static const char *confirmLabelForOption(const Opt &option) {
  if(option.type==OT_STATUS || !optEnabled(option)) return nullptr;
  if(option.type==OT_SUBMENU || option.type==OT_ACTION) return "Open";
  if(option.type==OT_TEXT || option.type==OT_DATETIME) return "Edit";
  if(option.type==OT_HOTKEY || isSwitchOption(option) || option.ch==C_btn) return "Change";
  return "Select";
}
// A button or a combination of buttons that is set.
static bool canClearOption(const Opt &option) {
  return optEnabled(option)&&(option.type==OT_HOTKEY||(option.type==OT_CHOICE&&option.ch==C_btn))&&
         strcasecmp(iniGet(option.key,option.def),"None");
}
static std::vector<FootItem> optionHints(const Opt &option) {
  std::vector<FootItem> hints;
  if(const char *confirm=confirmLabelForOption(option)) hints.push_back({"A",confirm});
  hints.push_back({"X","Info"});
  if(canResetOption(option)) hints.push_back({"Y","Reset"});
  if(canClearOption(option)) hints.push_back({"−","Remove"});
  hints.push_back({"B","Back"});
  return hints;
}

static ui::Row optionRow(const Opt &o) {
  ui::Row row;
  row.label=tr(o.label);
  row.enabled=optEnabled(o);
  if(isSwitchOption(o)){
    row.kind=ui::Row::Toggle;
    row.on=!strcmp(o.ch[choiceIdx(o)].label,"On");
    return row;
  }
  char value[256]; optValue(o,value,sizeof(value));
  row.value=o.type==OT_TEXT?value:uiText(value);
  if(o.type==OT_STATUS) row.valueColor=lsfgDllInstalled()?ui::GOOD:ui::WARNING;
  else if(o.type==OT_RANGE||(o.type==OT_CHOICE&&o.ch!=C_btn)) row.kind=ui::Row::Stepped;
  else row.kind=ui::Row::Opens;
  return row;
}
// The small sample of a color, with its top left corner at x, y.
static constexpr float SWATCH=24;
static void drawSwatch(float x,float y,SDL_Color color){
  ui::Round({x,y,SWATCH,SWATCH},7,{225,230,240,255});
  ui::Round({x+2,y+2,SWATCH-4,SWATCH-4},5,color);
}
static bool isColorOption(const Opt &o){ return o.key&&!strcmp(o.key,"Drastic/FirmwareColor"); }

static const char *captureButton(SDL_GameController *pad) {
  struct M { SDL_GameControllerButton b; const char *tok; };
  static const M map[] = {
    {SDL_CONTROLLER_BUTTON_B,"A"},{SDL_CONTROLLER_BUTTON_A,"B"},{SDL_CONTROLLER_BUTTON_Y,"X"},{SDL_CONTROLLER_BUTTON_X,"Y"}, // Nintendo labels
    {SDL_CONTROLLER_BUTTON_LEFTSHOULDER,"L"},{SDL_CONTROLLER_BUTTON_RIGHTSHOULDER,"R"},
    {SDL_CONTROLLER_BUTTON_LEFTSTICK,"StickL"},{SDL_CONTROLLER_BUTTON_RIGHTSTICK,"StickR"},
    {SDL_CONTROLLER_BUTTON_START,"Plus"},{SDL_CONTROLLER_BUTTON_BACK,"Minus"},
    {SDL_CONTROLLER_BUTTON_DPAD_UP,"Up"},{SDL_CONTROLLER_BUTTON_DPAD_DOWN,"Down"},
    {SDL_CONTROLLER_BUTTON_DPAD_LEFT,"Left"},{SDL_CONTROLLER_BUTTON_DPAD_RIGHT,"Right"},
  };
  (void)pad;
  Uint32 start = SDL_GetTicks();
  const Uint32 acceptAfter=start+120;
  // Ignore the button press that opened this screen without blocking the event
  // pump; new input is accepted after the short release/debounce deadline.
  SDL_Event e;
  while (SDL_PollEvent(&e)) { /* flush */ }
  for (;;) {
    while (SDL_PollEvent(&e)) {
      if (!SDL_TICKS_PASSED(SDL_GetTicks(),acceptAfter)) continue;
      if (e.type == SDL_CONTROLLERBUTTONDOWN) {
        for (auto &m : map) if (e.cbutton.button == m.b) return m.tok;
      } else if (e.type == SDL_CONTROLLERAXISMOTION) { // ZL/ZR are analog triggers on Switch
        if (e.caxis.axis == SDL_CONTROLLER_AXIS_TRIGGERLEFT  && e.caxis.value > 16000) return "ZL";
        if (e.caxis.axis == SDL_CONTROLLER_AXIS_TRIGGERRIGHT && e.caxis.value > 16000) return "ZR";
      } else if (e.type == SDL_QUIT) return "";
    }
    int remain = 6 - (int)((SDL_GetTicks() - start) / 1000);
    if (remain <= 0) return ""; // timed out -> cancel, keep current binding
    g_page();
    const SDL_FRect box=ui::Popup(ui::PopupWidth(620),180);
    ui::Line({box.x+28,box.y+38,box.w-56,44},tr("Press a button to bind"),25,ui::INK,0,true,true);
    char sub[64]; snprintf(sub,sizeof(sub),tr("%ds to cancel"), remain);
    ui::Line({box.x+28,box.y+96,box.w-56,30},sub,20,ui::SOFT,0);
    presentUi();
    const Uint32 now=SDL_GetTicks();
    const Uint32 nextTick=std::min(start+6000,now+1000);
    waitForNextUiFrame(false,nextTick);
  }
}

static std::string captureButtonCombo(SDL_GameController *pad,const char *label) {
  struct M { SDL_GameControllerButton button; const char *token; };
  static const M buttons[] = {
    {SDL_CONTROLLER_BUTTON_B,"A"},{SDL_CONTROLLER_BUTTON_A,"B"},
    {SDL_CONTROLLER_BUTTON_Y,"X"},{SDL_CONTROLLER_BUTTON_X,"Y"},
    {SDL_CONTROLLER_BUTTON_LEFTSHOULDER,"L"},{SDL_CONTROLLER_BUTTON_RIGHTSHOULDER,"R"},
    {SDL_CONTROLLER_BUTTON_LEFTSTICK,"StickL"},{SDL_CONTROLLER_BUTTON_RIGHTSTICK,"StickR"},
    {SDL_CONTROLLER_BUTTON_START,"Plus"},{SDL_CONTROLLER_BUTTON_BACK,"Minus"},
    {SDL_CONTROLLER_BUTTON_DPAD_UP,"Up"},{SDL_CONTROLLER_BUTTON_DPAD_DOWN,"Down"},
    {SDL_CONTROLLER_BUTTON_DPAD_LEFT,"Left"},{SDL_CONTROLLER_BUTTON_DPAD_RIGHT,"Right"},
  };
  if(!pad) return {};
  constexpr unsigned triggerLeftBit=(unsigned)(sizeof(buttons)/sizeof(*buttons));
  constexpr unsigned triggerRightBit=triggerLeftBit+1;
  // Right stick, one direction at a time.
  static const char *directions[]={"RS Up","RS Down","RS Left","RS Right"};
  constexpr unsigned directionBit=triggerRightBit+1;
  constexpr Uint32 directionMask=(Uint32)15<<directionBit;
  auto heldMask=[&](){
    Uint32 mask=0;
    SDL_GameControllerUpdate();
    for(unsigned i=0;i<sizeof(buttons)/sizeof(*buttons);i++)
      if(SDL_GameControllerGetButton(pad,buttons[i].button)) mask|=(Uint32)1u<<i;
    if(SDL_GameControllerGetAxis(pad,SDL_CONTROLLER_AXIS_TRIGGERLEFT)>16000) mask|=(Uint32)1u<<triggerLeftBit;
    if(SDL_GameControllerGetAxis(pad,SDL_CONTROLLER_AXIS_TRIGGERRIGHT)>16000) mask|=(Uint32)1u<<triggerRightBit;
    const int x=SDL_GameControllerGetAxis(pad,SDL_CONTROLLER_AXIS_RIGHTX),y=SDL_GameControllerGetAxis(pad,SDL_CONTROLLER_AXIS_RIGHTY);
    if(std::max(std::abs(x),std::abs(y))>20000)
      mask|=(Uint32)1u<<(directionBit+(std::abs(x)>std::abs(y)?(x<0?2:3):(y<0?0:1)));
    return mask;
  };
  auto maskText=[&](Uint32 mask){
    std::string value;
    auto append=[&](const char *token){ if(!value.empty()) value+='+'; value+=token; };
    for(unsigned i=0;i<sizeof(buttons)/sizeof(*buttons);i++) if(mask&((Uint32)1u<<i)) append(buttons[i].token);
    if(mask&((Uint32)1u<<triggerLeftBit)) append("ZL");
    if(mask&((Uint32)1u<<triggerRightBit)) append("ZR");
    for(unsigned i=0;i<4;i++) if(mask&((Uint32)1u<<(directionBit+i))) append(directions[i]);
    return value;
  };

  const Uint32 start=SDL_GetTicks();
  bool armed=false,started=false;
  Uint32 captured=0;
  SDL_Event event;
  for(;;){
    while(SDL_PollEvent(&event)) if(event.type==SDL_QUIT) return {};
    const Uint32 held=heldMask();
    if(!armed){
      if(!held) armed=true;
    } else if(held){
      started=true;
      captured|=captured&directionMask?held&~directionMask:held;
    } else if(started){
      return maskText(captured);
    }

    int remain=10-(int)((SDL_GetTicks()-start)/1000);
    if(remain<=0) return {};
    g_page();
    const SDL_FRect box=ui::Popup(ui::PopupWidth(760),250);
    ui::Line({box.x+28,box.y+24,box.w-56,44},tr(label),25,ui::INK,0,true,true);
    ui::Line({box.x+28,box.y+78,box.w-56,32},tr(armed?"Hold every button, then release them":"Release the button used to open this screen"),20,ui::SOFT,0,true);
    const std::string current=maskText(captured?captured:held);
    ui::Line({box.x+28,box.y+126,box.w-56,40},current.empty()?uiText("Waiting..."):current,25,current.empty()?ui::DISABLED:ui::BLUE,0,true);
    char sub[64]; snprintf(sub,sizeof(sub),tr("%ds to cancel"),remain);
    ui::Line({box.x+28,box.y+192,box.w-56,28},sub,18,ui::SOFT,0);
    presentUi();
    const Uint32 now=SDL_GetTicks();
    waitForNextUiFrame(false,std::min(start+10000,now+1000));
  }
}


static void showHelpCard(const char *section,const char *title,const char *kind,
                         const std::string &description,const char *current,
                         const char *scope) {
  constexpr float inset=28;
  const float width=ui::PopupWidth(800);
  std::string metadata=uiText(section&&*section?section:"Settings");
  for(const char *part:{kind,scope}) if(part&&*part&&uiText(part)!=metadata) metadata+="  -  "+uiText(part);
  const std::string heading=uiText(title);
  const auto lines=ui::Wrap(uiText(description.c_str()),width-inset*2,20);
  const int shown=std::min(16,(int)lines.size());
  const bool hasCurrent=current&&*current;
  const float height=118+shown*ui::LineHeight(20)+(hasCurrent?42:0)+20;
  for(;;){
    if(!beginUiFrame()) return;
    SDL_Event event;
    while(pollUiEvent(event)){
      pumpStick(event);
      int touchX=0,touchY=0;
      if(touchFeed(event,&touchX,&touchY)==TOUCH_TAP) return;
      if(event.type==SDL_CONTROLLERBUTTONDOWN &&
         (event.cbutton.button==BTN_CONFIRM ||
          event.cbutton.button==BTN_CANCEL ||
          event.cbutton.button==BTN_X)) return;
    }
    g_page();
    const SDL_FRect box=ui::Popup(width,height);
    ui::Line({box.x+inset,box.y+22,width-inset*2,40},heading,25,ui::INK,-1,true,true);
    ui::Line({box.x+inset,box.y+62,width-inset*2,26},metadata,17,ui::BLUE,-1,true);
    for(int line=0;line<shown;line++)
      ui::Line({box.x+inset,box.y+102+line*ui::LineHeight(20),width-inset*2,ui::LineHeight(20)},lines[line],20,ui::SOFT);
    if(hasCurrent)
      ui::Line({box.x+inset,box.y+height-56,width-inset*2,30},uiText("Current: ")+current,20,ui::INK,-1,true);
    drawFooterHints({{"B","Back"}});
    presentUi();
    waitForNextUiFrame();
  }
}

static void showOptionHelp(const char *section,const Opt &option,
                           const char *scope) {
  const SettingHelpInfo help=settingHelpFor(option);
  std::string current;
  if(option.type!=OT_SUBMENU && option.type!=OT_ACTION){
    char value[256]={}; optValue(option,value,sizeof(value));
    current=option.type==OT_TEXT?value:uiText(value);
  }
  showHelpCard(section,option.label,help.kind,help.text,current.c_str(),scope);
}

static const char *settingsScreenDescription(int screen) {
  switch(screen){
    case SCR_GRAPHICS: return "Selects the renderer, screen arrangement, scaling, post-processing, FPS display, and DraStic's 3D or visual compatibility options.";
    case SCR_ENHANCE: return "Contains true 3D enhancements alongside performance trade-offs and game-specific display workarounds. Use X Help on each option before changing it.";
    case SCR_FRAMEGEN: return "Configures LSFG 2x frame generation for Deko3D and Vulkan. It creates intermediate display frames but does not make Nintendo DS emulation run faster.";
    case SCR_AUDIO: return "Controls emulated sound, output volume, buffering latency, and the simulated Nintendo DS microphone.";
    case SCR_EMU: return "Controls DraStic CPU use, ROM loading, saves, the emulated clock, firmware identity, frame skipping, and fast-forward behavior.";
    case SCR_FRAMERATE: return "Controls frame skipping, fast-forward limits, and auto-fire timing. Frame skipping is a performance trade-off and can break visuals in some games.";
    case SCR_NETWORK: return "Controls optional DraStic gameplay features, Slot-2 accessories, Lua, and how in-game save data interacts with savestates or other emulators.";
    case SCR_CONTROLLER: return "Maps Nintendo DS controls, configures stick, motion, and USB-mouse stylus input, and assigns unique in-game hotkey combinations.";
    case SCR_FIRMWARE: return "Edits the user information reported by the emulated Nintendo DS firmware, including language, nickname, favorite color, and birthday.";
    default: return "Opens this group of emulator settings.";
  }
}

// A list that drops down from a row.
static int dropdown(const SDL_FRect &row,const char *const *labels,int count,int current,
                    bool localizeChoices,const SDL_Color *swatches) {
  constexpr float itemHeight=44,padding=10,textInset=18,markSpace=34;
  constexpr int textSize=20,maxVisible=8;
  const auto label=[&](int index){ return localizeChoices?tr(labels[index]):labels[index]; };
  const float sample=swatches?SWATCH+14:0;
  float widest=0;
  for(int index=0;index<count;++index) widest=std::max(widest,ui::TextWidth(label(index),textSize));
  SDL_FRect box{};
  box.w=std::ceil(std::clamp(widest+sample+(textInset+padding)*2+markSpace,240.f,row.w*(g_launcherPortrait?.95f:.75f)));
  box.x=row.x+row.w-box.w;
  const float bottom=SH-footerHeight()-12,spaceBelow=bottom-(row.y+row.h),spaceAbove=row.y-16;
  const float wanted=std::min(count,maxVisible)*itemHeight+padding*2;
  const bool below=spaceBelow>=wanted||spaceBelow>=spaceAbove;
  const int visible=std::clamp((int)(((below?spaceBelow:spaceAbove)-padding*2)/itemHeight),1,std::min(count,maxVisible));
  box.h=visible*itemHeight+padding*2;
  box.y=below?row.y+row.h+4:row.y-box.h-4;
  int selection=std::clamp(current,0,count-1);
  int top=std::clamp(selection-visible/2,0,std::max(0,count-visible));
  while(beginUiFrame()){
    SDL_Event event;
    navRepeat();
    while(pollUiEvent(event)){
      pumpStick(event);
      int x=0,y=0;
      const TouchKind touch=touchFeed(event,&x,&y);
      if(touchScrollList(touch,selection,top,count,visible)) continue;
      if(touch==TOUCH_TAP){
        const SDL_FRect list{box.x,box.y+padding,box.w,visible*itemHeight};
        return ui::Contains(list,(float)x,(float)y)?top+(int)((y-list.y)/itemHeight):-1;
      }
      if(event.type==SDL_CONTROLLERBUTTONDOWN){
        switch(event.cbutton.button){
          case SDL_CONTROLLER_BUTTON_DPAD_UP: selection=(selection+count-1)%count; break;
          case SDL_CONTROLLER_BUTTON_DPAD_DOWN: selection=(selection+1)%count; break;
          case BTN_CONFIRM: return selection;
          case BTN_CANCEL: return -1;
        }
      }
      if(selection<top) top=selection;
      if(selection>=top+visible) top=selection-visible+1;
    }
    g_page();
    fillRect(0,0,SW,SH,{0,0,0,100});
    ui::Shadow(box,20);
    ui::Round(box,20,ui::POPUP);
    for(int index=top;index<top+visible;++index){
      const SDL_FRect item{box.x+padding,box.y+padding+(index-top)*itemHeight,box.w-padding*2,itemHeight};
      const bool selected=index==selection;
      if(selected) ui::Round(item,12,ui::INK);
      if(swatches) drawSwatch(item.x+textInset-4,item.y+(item.h-SWATCH)/2,swatches[index]);
      ui::Line({item.x+textInset+sample,item.y,item.w-textInset*2-sample-markSpace,item.h},label(index),textSize,selected?ui::ON_INK:ui::INK,-1,selected);
      if(index==current) ui::Symbol(ui::Icon::Check,item.x+item.w-26,item.y+item.h/2,26,selected?ui::ON_INK:ui::ACCENT);
    }
    if(count>visible){
      const float track=visible*itemHeight,thumb=std::max(24.f,track*visible/count);
      ui::Round({box.x+box.w-7,box.y+padding+(track-thumb)*top/(count-visible),4,thumb},2,ui::ACCENT);
    }
    drawFooterHints({{"A","Select"},{"B","Back"}});
    presentUi();
    waitForNextUiFrame();
  }
  return -1;
}
static void optChoosePopup(const Opt &o,const SDL_FRect &row) {
  if(o.type!=OT_CHOICE || o.nch<=0) return;
  std::vector<const char*> labels;
  labels.reserve(o.nch);
  for(int i=0;i<o.nch;++i) labels.push_back(o.ch[i].label);
  const int idx=dropdown(row,labels.data(),o.nch,choiceIdx(o),true,isColorOption(o)?C_firmwareColorRgb:nullptr);
  if(idx>=0)
    iniSet(o.key,o.ch[idx].val);
}

// A slider for an option with a range of values.
static void optRangePopup(const Opt &o) {
  int value=std::clamp(atoi(iniGet(o.key,o.def)),o.lo,o.hi);
  const int large=std::max(o.step,(o.hi-o.lo)/20/o.step*o.step);
  constexpr float height=300,inset=40;
  const float width=ui::PopupWidth(800);
  const SDL_FRect box=ui::PopupRect(width,height);
  const float trackX=box.x+inset,trackW=width-inset*2,trackY=box.y+148,buttonW=(trackW-12)/2;
  const SDL_FRect cancel{trackX,box.y+height-82,buttonW,56},apply{trackX+buttonW+12,cancel.y,buttonW,56};
  const auto at=[&](float x){
    const float part=std::clamp((x-trackX)/trackW,0.f,1.f)*(o.hi-o.lo);
    return std::clamp(o.lo+(int)std::lround(part/o.step)*o.step,o.lo,o.hi);
  };
  const auto save=[&]{ iniSet(o.key,std::to_string(value).c_str()); };
  bool dragging=false;
  while(beginUiFrame()){
    SDL_Event event;
    navRepeat();
    while(pollUiEvent(event)){
      pumpStick(event);
      if(event.type==SDL_FINGERDOWN||event.type==SDL_FINGERMOTION||event.type==SDL_FINGERUP){
        float x=0,y=0; touchUiPoint(event.tfinger.x,event.tfinger.y,x,y);
        if(event.type==SDL_FINGERDOWN) dragging=x>=trackX-30&&x<=trackX+trackW+30&&std::fabs(y-trackY)<=36;
        if(dragging) value=at(x);
        const bool released=event.type==SDL_FINGERUP;
        touchFeed(event,nullptr,nullptr);
        if(released&&!dragging&&ui::Contains(apply,x,y)){ save(); return; }
        if(released&&!dragging&&ui::Contains(cancel,x,y)) return;
        if(released) dragging=false;
        continue;
      }
      if(event.type!=SDL_CONTROLLERBUTTONDOWN) continue;
      switch(event.cbutton.button){
        case SDL_CONTROLLER_BUTTON_DPAD_LEFT: value-=o.step; break;
        case SDL_CONTROLLER_BUTTON_DPAD_RIGHT: value+=o.step; break;
        case SDL_CONTROLLER_BUTTON_DPAD_DOWN: case SDL_CONTROLLER_BUTTON_LEFTSHOULDER: value-=large; break;
        case SDL_CONTROLLER_BUTTON_DPAD_UP: case SDL_CONTROLLER_BUTTON_RIGHTSHOULDER: value+=large; break;
        case BTN_Y: value=atoi(o.def); break;
        case BTN_CONFIRM: save(); return;
        case BTN_CANCEL: return;
      }
      value=std::clamp(value,o.lo,o.hi);
    }
    g_page();
    ui::Popup(width,height);
    const std::string current=std::to_string(value);
    const float valueWidth=std::min(ui::TextWidth(current,30)+2,trackW/2);
    ui::Line({trackX,box.y+26,trackW-valueWidth-20,44},tr(o.label),25,ui::INK,-1,true,true);
    ui::Line({trackX+trackW-valueWidth,box.y+26,valueWidth,44},current,30,ui::ACCENT,1);
    ui::Line({trackX,trackY-56,trackW,28},std::to_string(o.lo),17,ui::SOFT);
    ui::Line({trackX,trackY-56,trackW,28},std::to_string(o.hi),17,ui::SOFT,1);
    const float position=(float)(value-o.lo)/std::max(1,o.hi-o.lo);
    ui::Progress({trackX,trackY-5,trackW,10},position);
    ui::Round({trackX+position*trackW-15,trackY-15,30,30},15,ui::INK);
    ui::Button(cancel,tr("Cancel"),false);
    ui::Button(apply,tr("Apply"),true);
    drawFooterHints({{"A","Apply"},{"Y","Reset"},{"B","Cancel"}});
    presentUi();
    waitForNextUiFrame();
  }
}

// What A does to an option.
static void optActivate(const Opt &o,const SDL_FRect &row) {
  if(!optEnabled(o)) return;
  if(o.type==OT_CHOICE&&o.nch>2) optChoosePopup(o,row);
  else if(o.type==OT_RANGE) optRangePopup(o);
  else if(o.type==OT_CHOICE) optAdjust(o,1);
}

static void chooseCustomShader(const Opt &option,const SDL_FRect &row) {
  std::vector<CustomShaderInfo> shaders=customShaderList();
  if(shaders.empty()){
    modalMessageStatic("No custom shaders found",
                 {"Copy DraStic .dfx/.dsd shader files to:",
                  "/switch/drastic/shaders/"});
    return;
  }
  const bool vulkan=!strcmp(iniGet("Wrapper/Renderer","deko3d"),"vk");
  const bool deko=!strcmp(iniGet("Wrapper/Renderer","deko3d"),"deko3d");
  std::vector<std::string> labelStorage;
  std::vector<const char*> labels;
  labelStorage.reserve(shaders.size()); labels.reserve(shaders.size());
  int current=-1;
  const char *configured=iniGet(option.key,option.def);
  for(size_t index=0;index<shaders.size();index++){
    std::string label=shaders[index].name;
    if(vulkan&&!shaders[index].vulkanReady) { label+="  "; label+=tr("[Vulkan pack missing]"); }
    if(deko&&!shaders[index].dekoReady){ label+="  "; label+=tr("[Deko3D pack missing]"); }
    labelStorage.push_back(std::move(label));
    if(!strcmp(shaders[index].relative.c_str(),configured)) current=(int)index;
  }
  for(const std::string &label:labelStorage) labels.push_back(label.c_str());
  int selected=dropdown(row,labels.data(),(int)labels.size(),current);
  if(selected<0||selected>=(int)shaders.size()) return;
  if(deko&&!shaders[selected].dekoReady){
    modalMessage(tr("Deko3D shader pack missing"),
                 {shaders[selected].name,
                  tr("Install the compiled .dfx.nxdk folder beside the shader.")});
    return;
  }
  if(vulkan&&!shaders[selected].vulkanReady){
    modalMessage(tr("Vulkan shader pack missing"),
                 {shaders[selected].name,
                  tr("Install the compiled .dfx.nxvk folder beside the shader.")});
    return;
  }
  iniSet(option.key,shaders[selected].relative.c_str());
  iniSet("Wrapper/VideoFilter","custom");
}

struct LauncherLayoutRect {
  float x, y, width, height;
};

static float layoutClamp(float value,float minimum,float maximum) {
  return std::max(minimum,std::min(value,maximum));
}

static float layoutFloat(const char *key,float fallback) {
  const char *text=iniGet(key,"");
  char *end=nullptr;
  float value=std::strtof(text?text:"",&end);
  return end&&end!=text&&!*end&&std::isfinite(value)?value:fallback;
}

static void constrainLauncherLayoutRect(LauncherLayoutRect &rect) {
  rect.width=layoutClamp(rect.width,0.08f,1.0f);
  rect.height=layoutClamp(rect.height,0.08f,1.0f);
  rect.x=layoutClamp(rect.x,0.0f,1.0f-rect.width);
  rect.y=layoutClamp(rect.y,0.0f,1.0f-rect.height);
}

/* drivingAxis: 1 keeps width, 0 keeps height, -1 changes the closer side. */
static void setLauncherLayoutAspect(LauncherLayoutRect &rect,
                                    float physicalAspect,int drivingAxis,
                                    bool preserveCenter) {
  constexpr float GAME_WIDTH=1280.0f;
  constexpr float GAME_HEIGHT=720.0f;
  const float normalizedAspect=physicalAspect*GAME_HEIGHT/GAME_WIDTH;
  const float centerX=rect.x+rect.width*0.5f;
  const float centerY=rect.y+rect.height*0.5f;
  const float fromWidth=rect.width/normalizedAspect;
  if(drivingAxis<0){
    const float widthCost=std::fabs(fromWidth-rect.height)*GAME_HEIGHT;
    const float heightCost=
        std::fabs(rect.height*normalizedAspect-rect.width)*GAME_WIDTH;
    drivingAxis=widthCost<=heightCost?1:0;
  }
  float height=drivingAxis?fromWidth:rect.height;
  const float minimumHeight=std::max(0.08f,0.08f/normalizedAspect);
  const float maximumHeight=std::min(1.0f,1.0f/normalizedAspect);
  height=layoutClamp(height,minimumHeight,maximumHeight);
  rect.height=height;
  rect.width=height*normalizedAspect;
  if(preserveCenter){
    rect.x=centerX-rect.width*0.5f;
    rect.y=centerY-rect.height*0.5f;
  }
  rect.x=layoutClamp(rect.x,0.0f,1.0f-rect.width);
  rect.y=layoutClamp(rect.y,0.0f,1.0f-rect.height);
}

static float launcherNativeAspect(int rotation) {
  return rotation&1?3.0f/4.0f:4.0f/3.0f;
}

static void normalizeLauncherLayout(LauncherLayoutRect (&rects)[2],
                                    int rotation) {
  const float aspect=launcherNativeAspect(rotation);
  for(LauncherLayoutRect &rect:rects)
    setLauncherLayoutAspect(rect,aspect,-1,true);
}

static void resetLauncherLayout(LauncherLayoutRect (&rects)[2],int rotation) {
  constexpr float GAME_WIDTH=1280.0f;
  constexpr float GAME_HEIGHT=720.0f;
  const float normalizedAspect=
      launcherNativeAspect(rotation)*GAME_HEIGHT/GAME_WIDTH;
  const float height=std::min(0.84f,0.44f/normalizedAspect);
  const float width=height*normalizedAspect;
  rects[0]={0.25f-width*0.5f,0.5f-height*0.5f,width,height};
  rects[1]={0.75f-width*0.5f,0.5f-height*0.5f,width,height};
}

static void saveLauncherLayout(const LauncherLayoutRect (&rects)[2],
                               bool aspectLock) {
  static const char *keys[2][4]={
    {"Wrapper/CustomTopX","Wrapper/CustomTopY",
     "Wrapper/CustomTopW","Wrapper/CustomTopH"},
    {"Wrapper/CustomBottomX","Wrapper/CustomBottomY",
     "Wrapper/CustomBottomW","Wrapper/CustomBottomH"},
  };
  for(int screen=0;screen<2;screen++){
    const float values[]={rects[screen].x,rects[screen].y,
                          rects[screen].width,rects[screen].height};
    for(int field=0;field<4;field++){
      char text[24];
      snprintf(text,sizeof(text),"%.8g",values[field]);
      iniSet(keys[screen][field],text);
    }
  }
  iniSet("Wrapper/CustomAspectLock",aspectLock?"true":"false");
  iniSet("Wrapper/Layout","custom");
}

static float launcherLayoutAxis(SDL_GameController *pad,
                                SDL_GameControllerAxis axis) {
  if(!pad) return 0.0f;
  const int value=SDL_GameControllerGetAxis(pad,axis);
  if(std::abs(value)<6000) return 0.0f;
  return layoutClamp((float)value/32767.0f,-1.0f,1.0f);
}

static std::vector<FootItem> layoutEditorFooter(){
  return {{"L-Stick / D-Pad","Move"},{"R-Stick","Resize"},{"X","Screen"},{"Y","Reset"},{"R","Lock"},{"A","Save"},{"B","Cancel"}};
}
// The editor's picture of the display, below a line with the state of the selected screen.
static SDL_FRect layoutEditorCanvas(){
  const float top=ui::TOP+40,room=SH-footerHeight()-40-top;
  const float width=std::min(SW-ui::Margin()*2,room*16/9),height=width*9/16;
  return {(SW-width)/2,top+(room-height)/2,width,height};
}
static void editCustomLayout(SDL_GameController *pad,const char *ctx) {
  const std::string background=iniGet("Wrapper/Background","");
  std::string imageError;
  BackgroundSurface backgroundImage{nullptr,SDL_FreeSurface};
  if(!background.empty()&&background.rfind("builtin:",0)!=0)
    backgroundImage=loadBackgroundImage(background,imageError);
  std::unique_ptr<SDL_Texture,decltype(&SDL_DestroyTexture)> backgroundTexture{
      backgroundImage?SDL_CreateTextureFromSurface(g_ren,backgroundImage.get()):nullptr,
      SDL_DestroyTexture};
  const int imageWidth=backgroundImage?backgroundImage->w:0;
  const int imageHeight=backgroundImage?backgroundImage->h:0;
  backgroundImage.reset();
  if(backgroundTexture)SDL_SetTextureBlendMode(backgroundTexture.get(),SDL_BLENDMODE_BLEND);
  const std::string editorTitle=
      std::string(LauncherLocalization::Translate("Custom screen layout"));
  const std::string editorScope=std::string(LauncherLocalization::Translate(
      ctx&&*ctx?"Per-game setting":"Global setting"));
  const std::string topScreen=
      std::string(LauncherLocalization::Translate("Top screen"));
  const std::string touchScreen=
      std::string(LauncherLocalization::Translate("Touch screen"));
  LauncherLayoutRect rects[2]={
    {layoutFloat("Wrapper/CustomTopX",0.03f),
     layoutFloat("Wrapper/CustomTopY",0.20666667f),
     layoutFloat("Wrapper/CustomTopW",0.44f),
     layoutFloat("Wrapper/CustomTopH",0.58666667f)},
    {layoutFloat("Wrapper/CustomBottomX",0.53f),
     layoutFloat("Wrapper/CustomBottomY",0.20666667f),
     layoutFloat("Wrapper/CustomBottomW",0.44f),
     layoutFloat("Wrapper/CustomBottomH",0.58666667f)},
  };
  for(LauncherLayoutRect &rect:rects) constrainLauncherLayoutRect(rect);
  const int rotation=std::max(0,std::min(atoi(iniGet("Wrapper/Rotation","0")),3));
  bool aspectLock=!strcmp(iniGet("Wrapper/CustomAspectLock","true"),"true");
  if(aspectLock) normalizeLauncherLayout(rects,rotation);
  int selected=0;
  const auto screenBox=[&](int screen){
    const SDL_FRect canvas=layoutEditorCanvas();
    const LauncherLayoutRect &rect=rects[screen];
    return SDL_FRect{canvas.x+rect.x*canvas.w,canvas.y+rect.y*canvas.h,rect.width*canvas.w,rect.height*canvas.h};
  };
  // The editor takes the whole page, and all the buttons.
  struct HiddenRail {
    Rail *rail=std::exchange(g_rail,nullptr);
    ~HiddenRail(){ g_rail=rail; }
  } hiddenRail;
  const PageScope page([&]{
    drawPageFrame(editorTitle,editorScope);
    const SDL_FRect canvas=layoutEditorCanvas();
    ui::Round({canvas.x-8,canvas.y-8,canvas.w+16,canvas.h+16},16,ui::TILE);
    ui::Fill(canvas,{7,10,15,255});
    if(backgroundTexture){
      const bool portrait=rotation&1;
      const float logicalWidth=portrait?canvas.h:canvas.w,logicalHeight=portrait?canvas.w:canvas.h;
      float sx=logicalWidth/imageWidth,sy=logicalHeight/imageHeight;
      const std::string fit=iniGet("Wrapper/BackgroundFit","contain");
      if(fit!="stretch")sx=sy=fit=="fill"?std::max(sx,sy):std::min(sx,sy);
      const float width=imageWidth*sx,height=imageHeight*sy;
      const SDL_FRect destination{canvas.x+(canvas.w-width)/2,canvas.y+(canvas.h-height)/2,width,height};
      const ui::Clip clip(canvas);
      SDL_RenderCopyExF(g_ren,backgroundTexture.get(),nullptr,&destination,rotation*90.0,nullptr,SDL_FLIP_NONE);
    }else if(background.rfind("builtin:",0)==0){
      ui::Fill(canvas,background=="builtin:white"?SDL_Color{245,245,245,255}:
        background=="builtin:pink"?SDL_Color{246,198,192,255}:
        background=="builtin:navy"?SDL_Color{43,56,86,255}:SDL_Color{34,34,34,255});
    }
    drawOutline(canvas,1,{255,255,255,40});

    for(int pass=0;pass<2;pass++){
      const int screen=pass==1?selected:1-selected;
      const bool current=screen==selected;
      const SDL_FRect box=screenBox(screen);
      const SDL_Color color=current?ui::ACCENT:SDL_Color{190,202,216,255};
      ui::Fill(box,current?SDL_Color{33,126,158,105}:SDL_Color{95,104,116,70});
      drawOutline(box,current?4:2,color);
      const std::string &label=screen?touchScreen:topScreen;
      const float width=ui::TextWidth(label,18)+26;
      if(box.w>width+20&&box.h>46){
        ui::Round({box.x+10,box.y+10,width,30},15,{8,14,26,225});
        ui::Line({box.x+10,box.y+10,width,30},label,18,color,0);
      }
    }

    const LauncherLayoutRect &rect=rects[selected];
    const float ratio=rect.height>0.0f
        ? rect.width*1280.0f/(rect.height*720.0f):0.0f;
    const float nativeAspect=launcherNativeAspect(rotation);
    const bool native=ratio>0.0f&&std::fabs(ratio/nativeAspect-1.0f)<=0.005f;
    std::string ratioText;
    if(native) ratioText=tr(rotation&1?"Native 3:4":"Native 4:3");
    else {
      char numeric[24];snprintf(numeric,sizeof(numeric),"%.2f:1",ratio);
      ratioText=uiText("Current ratio")+" "+numeric;
    }
    const std::string &screenName=selected?touchScreen:topScreen;
    const float nameWidth=ui::TextWidth(screenName,20)+2;
    const SDL_FRect status{canvas.x,canvas.y-44,canvas.w,32};
    ui::Line(status,screenName,20,ui::INK);
    ui::Line({status.x+nameWidth+16,status.y,status.w/2-nameWidth-16,status.h},ratioText,20,native?ui::GOOD:ui::ORANGE);
    ui::Line({status.x+status.w/2,status.y,status.w/2,status.h},tr(aspectLock?"Aspect lock: On":"Aspect lock: Off"),20,
             aspectLock?ui::GOOD:ui::ORANGE,1);
  });
  beginScreenFx();

  for(;;){
    if(!beginUiFrame()) return;
    float moveX=0.0f,moveY=0.0f,sizeX=0.0f,sizeY=0.0f;
    SDL_Event event;
    while(pollUiEvent(event)){
      int touchX=0,touchY=0;
      const TouchKind touch=touchFeed(event,&touchX,&touchY);
      if(event.type==SDL_CONTROLLERBUTTONDOWN){
        const bool resize=pad&&SDL_GameControllerGetAxis(
            pad,SDL_CONTROLLER_AXIS_TRIGGERLEFT)>16000;
        const bool coarse=pad&&SDL_GameControllerGetAxis(
            pad,SDL_CONTROLLER_AXIS_TRIGGERRIGHT)>16000;
        const float step=coarse?0.02f:0.006f;
        if(event.cbutton.button==BTN_CONFIRM){
          saveLauncherLayout(rects,aspectLock);
          if(g_active==&g_global&&!storeSave(g_global,LAUNCHER_INI)){
            modalMessage(editorTitle.c_str(),
                         {tr("Could not save launcher.ini."),
                          tr("The layout is still kept for this session.")});
          } else {
            toastStatic(g_active==&g_global?"Global custom layout saved":
                        "Per-game custom layout saved");
          }
          return;
        }
        if(event.cbutton.button==BTN_CANCEL) return;
        if(event.cbutton.button==BTN_X) selected^=1;
        else if(event.cbutton.button==SDL_CONTROLLER_BUTTON_X)
          resetLauncherLayout(rects,rotation);
        else if(event.cbutton.button==SDL_CONTROLLER_BUTTON_RIGHTSHOULDER){
          aspectLock=!aspectLock;
          if(aspectLock) normalizeLauncherLayout(rects,rotation);
        } else if(event.cbutton.button==SDL_CONTROLLER_BUTTON_DPAD_LEFT)
          (resize?sizeX:moveX)-=step;
        else if(event.cbutton.button==SDL_CONTROLLER_BUTTON_DPAD_RIGHT)
          (resize?sizeX:moveX)+=step;
        else if(event.cbutton.button==SDL_CONTROLLER_BUTTON_DPAD_UP)
          (resize?sizeY:moveY)-=step;
        else if(event.cbutton.button==SDL_CONTROLLER_BUTTON_DPAD_DOWN)
          (resize?sizeY:moveY)+=step;
      }
      if(touch==TOUCH_TAP){
        if(touchY<ui::TOP-8) return;
        for(int screen=1;screen>=0;screen--)
          if(ui::Contains(screenBox(screen),(float)touchX,(float)touchY)){ selected=screen;break; }
      }
    }

    moveX+=launcherLayoutAxis(pad,SDL_CONTROLLER_AXIS_LEFTX)*0.004f;
    moveY+=launcherLayoutAxis(pad,SDL_CONTROLLER_AXIS_LEFTY)*0.004f;
    sizeX+=launcherLayoutAxis(pad,SDL_CONTROLLER_AXIS_RIGHTX)*0.004f;
    sizeY+=launcherLayoutAxis(pad,SDL_CONTROLLER_AXIS_RIGHTY)*0.004f;
    LauncherLayoutRect &rect=rects[selected];
    if(moveX||moveY||sizeX||sizeY){
      rect.x+=moveX;
      rect.y+=moveY;
      rect.width+=sizeX;
      rect.height+=sizeY;
      if(aspectLock&&(sizeX||sizeY)){
        const int widthDrives=std::fabs(sizeX*1280.0f)>=
                              std::fabs(sizeY*720.0f);
        setLauncherLayoutAspect(rect,launcherNativeAspect(rotation),
                                widthDrives,false);
      } else {
        constrainLauncherLayoutRect(rect);
      }
    }

    g_page();
    drawFooterHints(layoutEditorFooter());
    drawFadeIn();
    presentUi();
    waitForNextUiFrame(true,SDL_GetTicks()+16);
  }
}

static bool leapYear(int year) {
  return (year%4==0 && year%100!=0) || year%400==0;
}

static int daysInMonth(int year,int month) {
  static const int days[]={31,28,31,30,31,30,31,31,30,31,30,31};
  return month==2 ? days[1]+(leapYear(year)?1:0) : days[month-1];
}

static void editCustomClock(const Opt &option) {
  struct tm date{};
  if(!localTimeFromMillis(iniGet(option.key,option.def),date)) {
    time_t now=time(nullptr);
    localtime_r(&now,&date);
  }
  date.tm_sec=0;
  int values[]={date.tm_year+1900,date.tm_mon+1,date.tm_mday,
                date.tm_hour,date.tm_min};
  static const char *labels[]={"Year","Month","Day","Hour","Minute"};
  int selected=0;
  const auto change=[&](int delta){
    const int lo[]={2000,1,1,0,0};
    const int hi[]={2099,12,daysInMonth(values[0],values[1]),23,59};
    values[selected]+=delta;
    if(values[selected]<lo[selected]) values[selected]=hi[selected];
    if(values[selected]>hi[selected]) values[selected]=lo[selected];
    values[2]=std::min(values[2],daysInMonth(values[0],values[1]));
  };
  const auto save=[&]{
    struct tm result{};
    result.tm_year=values[0]-1900;
    result.tm_mon=values[1]-1;
    result.tm_mday=values[2];
    result.tm_hour=values[3];
    result.tm_min=values[4];
    result.tm_isdst=-1;
    const time_t seconds=mktime(&result);
    if(seconds==(time_t)-1) return;
    char timestamp[32];
    snprintf(timestamp,sizeof(timestamp),"%lld",(long long)seconds*1000LL);
    iniSet(option.key,timestamp);
  };
  const auto row=[&](int index){
    char value[16];
    snprintf(value,sizeof(value),index==0?"%04d":"%02d",values[index]);
    ui::Row item;
    item.label=tr(labels[index]);
    item.value=value;
    item.kind=ui::Row::Stepped;
    return item;
  };
  ui::List list;
  const float width=ui::PopupWidth(560),height=402;
  for(;;) {
    if(!beginUiFrame()) return;
    SDL_Event event;
    navRepeat();
    while(pollUiEvent(event)) {
      pumpStick(event);
      int x=0,y=0;
      if(touchFeed(event,&x,&y)==TOUCH_TAP) {
        const int hit=list.Hit((float)x,(float)y);
        if(hit<0) continue;
        selected=hit;
        if(const int arrow=list.HitArrow(row(hit),(float)x)) change(arrow);
      }
      if(event.type!=SDL_CONTROLLERBUTTONDOWN) continue;
      switch(event.cbutton.button){
        case SDL_CONTROLLER_BUTTON_DPAD_UP: selected=(selected+4)%5; break;
        case SDL_CONTROLLER_BUTTON_DPAD_DOWN: selected=(selected+1)%5; break;
        case SDL_CONTROLLER_BUTTON_DPAD_LEFT: change(-1); break;
        case SDL_CONTROLLER_BUTTON_DPAD_RIGHT: change(1); break;
        case BTN_CONFIRM: save(); return;
        case BTN_CANCEL: return;
      }
    }
    g_page();
    const SDL_FRect box=ui::Popup(width,height);
    ui::Line({box.x+28,box.y+22,width-56,40},tr("Custom clock"),25,ui::INK,-1,true,true);
    ui::Line({box.x+28,box.y+62,width-56,28},tr("Starting date and time (local)"),18,ui::SOFT,-1,true);
    list.Layout({box.x+14,box.y+106,width-28,270},5);
    list.Draw(selected,row);
    drawFooterHints({{"A","Save"},{"B","Cancel"}});
    presentUi();
    waitForNextUiFrame();
  }
}

static const Opt *findHotkeyConflict(const Opt &option,
                                     const std::string &combo) {
  if(combo.empty() || !strcasecmp(combo.c_str(), "None")) return nullptr;
  for(int screen=0;screen<SCR_COUNT;screen++){
    const Screen &candidateScreen=g_screens[screen];
    for(int index=0;index<candidateScreen.n;index++){
      const Opt &candidate=candidateScreen.opts[index];
      if(candidate.type!=OT_HOTKEY || !candidate.key ||
         !strcmp(candidate.key,option.key)) continue;
      if(!strcasecmp(iniGet(candidate.key,candidate.def),combo.c_str()))
        return &candidate;
    }
  }
  return nullptr;
}

static bool resetOption(const Opt &option){
  if(!canResetOption(option))return false;
  if(g_active==&g_game){
    const bool existed=storeHas(g_game,option.key);storeRemove(g_game,option.key);return existed;
  }
  const bool changed=strcmp(storeGet(*g_active,option.key,option.def),option.def)!=0;
  iniSet(option.key,option.def);return changed;
}
static bool optVisible(const Opt &o) {
  if(!o.key) return true;
  const bool lsfgOn=strcmp(iniGet("Wrapper/LSFGEnabled","false"),"true")==0;
  const bool fixedMode=strcmp(iniGet("Wrapper/LSFGMode","adaptive"),"fixed")==0;
  const bool makoScalerOn=strcmp(iniGet("Wrapper/MakoScaler","false"),"true")==0;
  if(!strcmp(o.key,"Wrapper/LSFGMode")||!strcmp(o.key,"Wrapper/LSFGFlowScale")||
     !strcmp(o.key,"Wrapper/LSFGPerformance"))
    return lsfgOn;
  if(!strcmp(o.key,"Wrapper/LSFGMultiplier")) return lsfgOn && fixedMode;
  if(!strcmp(o.key,"Wrapper/LSFGTargetFps")) return lsfgOn && !fixedMode;
  if(!strcmp(o.key,"Wrapper/MakoScalerSharpness")) return makoScalerOn;
  return true;
}

static int s_setSel[SCR_COUNT]={0};
static void runSettings(int scr, SDL_GameController *pad, const char *ctx) {
  if(scr==SCR_FRAMEGEN){
    normalizeLsfgStore(g_global);
    if(g_active!=&g_global) normalizeLsfgStore(*g_active);
  }
  const Screen &base=g_screens[scr];
  Screen S=base;
  std::vector<Opt> visibleRows;
  auto rebuildVisible=[&]{
    visibleRows.clear();
    visibleRows.reserve(base.n);
    for(int i=0;i<base.n;++i)
      if(optVisible(base.opts[i])) visibleRows.push_back(base.opts[i]);
    S.opts=visibleRows.data();
    S.n=(int)visibleRows.size();
  };
  rebuildVisible();
  int &sel=s_setSel[scr];
  if(sel<0||sel>=S.n) sel=0;
  while(sel<S.n-1 && !optEnabled(S.opts[sel])) sel++;
  const SettingsPage open;
  ui::List list;
  const auto row=[&](int index){ return optionRow(S.opts[index]); };
  const PageScope page([&]{
    list.Layout(drawPageFrame(tr(S.title),ctx?ctx:""),S.n,{},g_rail!=nullptr);
    drawRows(list,sel,row);
    for(int index=0;index<S.n;index++){
      const int color=isColorOption(S.opts[index])?choiceIdx(S.opts[index]):-1;
      if(color<0) continue;
      // Left of the value's arrows.
      const SDL_FRect rect=list.RowRect(index);
      const float value=std::clamp(ui::TextWidth(tr(C_firmwareColor[color].label),20)+2,104.f,rect.w*.45f);
      drawSwatch(rect.x+rect.w-value-84-SWATCH,rect.y+(rect.h-SWATCH)/2,C_firmwareColorRgb[color]);
    }
  });
  for(;;){
    if(!beginUiFrame()||railLeaving()) return;
    rebuildVisible();
    if(sel<0||sel>=S.n) sel=std::max(0,S.n-1);
    SDL_Event e;
    navRepeat();
    while(pollUiEvent(e)){
      const RowInput input=rowInput(e,list,S.n,sel,row);
      if(input.kind==RowInput::Back) return;
      const Opt o=S.opts[sel];
      if(input.kind==RowInput::Step){ optAdjust(o,input.value); rebuildVisible(); if(sel>=S.n) sel=std::max(0,S.n-1); }
      else if(input.kind==RowInput::Choose){
        if(o.type==OT_SUBMENU) runSettings(o.sub,pad,ctx);
        else if(o.type==OT_ACTION) editCustomLayout(pad,ctx);
        else if(o.type==OT_SHADER) chooseCustomShader(o,list.RowRect(sel));
        else if(o.type==OT_BACKGROUND) chooseBackground(o);
        else if(o.type==OT_DATETIME) editCustomClock(o);
        else if(o.type==OT_TEXT){
          char buf[128];
          if(promptText(tr(o.label), iniGet(o.key,o.def), buf, sizeof(buf))) iniSet(o.key,buf);
        }
        else if(o.type==OT_HOTKEY){
          const std::string combo=captureButtonCombo(pad,o.label);
          if(!combo.empty()){
            if(const Opt *conflict=findHotkeyConflict(o,combo))
              modalMessage(tr("Hotkey already assigned"),
                           {combo,tr("This combination is already used by:"),tr(conflict->label)});
            else iniSet(o.key,combo.c_str());
          }
        }
        else if(S.binds && o.type==OT_CHOICE && o.ch==C_btn){
          const char *tok=captureButton(pad);
          if(tok&&*tok) iniSet(o.key,tok);
        }
        else { optActivate(o,list.RowRect(sel)); rebuildVisible(); if(sel>=S.n) sel=std::max(0,S.n-1); }
        if(railLeaving()) return;
      }
      else if(input.kind==RowInput::Button&&input.value==BTN_X)
        showOptionHelp(S.title,o,ctx&&*ctx?"Per-game setting":"Global setting");
      else if(input.kind==RowInput::Button&&input.value==BTN_Y&&resetOption(o)){
        rebuildVisible();
        if(sel>=S.n) sel=std::max(0,S.n-1);
        toastStatic("Setting reset to default");
      }
      else if(input.kind==RowInput::Button&&input.value==SDL_CONTROLLER_BUTTON_BACK&&canClearOption(o))
        iniSet(o.key,"None");
    }
    g_page();
    drawPageHints(optionHints(S.opts[sel]));
    drawFadeIn();
    presentUi();
    waitForNextUiFrame();
  }
}
static std::string launcherUpdateStatusText() {
  const LauncherUpdateSnapshot snapshot=LauncherUpdate_GetSnapshot();
  switch(snapshot.state){
    case LauncherUpdateState::Checking: return uiText("Checking...");
    case LauncherUpdateState::UpdateAvailable: return snapshot.release.tag+" "+uiText("available");
    case LauncherUpdateState::UpToDate: return uiText("Up to date");
    case LauncherUpdateState::Downloading: {
      const uint64_t total=snapshot.total?snapshot.total:snapshot.release.assetSize;
      const uint64_t percent=total?std::min<uint64_t>(100,snapshot.downloaded*100/total):0;
      return uiText("Downloading")+" "+std::to_string(percent)+"%";
    }
    case LauncherUpdateState::ReadyToInstall: return uiText("Ready to install");
    case LauncherUpdateState::Installing: return uiText("Installing...");
    case LauncherUpdateState::Installed: return uiText("Ready to exit");
    case LauncherUpdateState::Cancelled: return uiText("Cancelled");
    case LauncherUpdateState::Error: return uiText("Check failed");
    case LauncherUpdateState::Idle: break;
  }
  return uiText("Installed")+" "+installedReleaseTag();
}

// A tap on the Check for Updates button arrives as this made-up controller button.
static constexpr int UPDATE_BUTTON_TAP=SDL_CONTROLLER_BUTTON_MAX;

static void launcherSettingsScreen() {
  static int sel=0;
  const int optionCount=(int)(sizeof(S_launcher)/sizeof(Opt));
  // Check for Updates is a button below the rows.
  const int keyRow=optionCount,updateRow=optionCount+1,count=optionCount+2;
  bool changed=false;
  auto applyChange=[&](){
    changed=true;
    const std::string previousLanguage(LauncherLocalization::Preference());
    LauncherLocalization::Initialize(storeGet(g_global,"Wrapper/Language","system"));
    if(!reloadUiFonts()){
      LauncherLocalization::Initialize(previousLanguage);
      storeSet(g_global,"Wrapper/Language",previousLanguage.c_str());
      (void)reloadUiFonts();
      toast(tr("Could not load the selected system font"));
    }
    applyLauncherAppearance();
    const int requested=atoi(storeGet(g_global,"Wrapper/LauncherRotation","0"));
    if(requested!=g_launcherRotation){
      if(configureLauncherOrientation(requested)){
        g_touch={};
        beginScreenFx();
      } else {
        storeSet(g_global,"Wrapper/LauncherRotation",
                 std::to_string(g_launcherRotation).c_str());
        toast(tr("Could not change launcher orientation"));
      }
    }
    uiAudioSetEnabled(strcmp(storeGet(g_global,"Wrapper/UiSounds","true"),"false")!=0);
  };
  auto finish=[&](){ if(changed) storeSave(g_global,LAUNCHER_INI); };
  const SettingsPage open;
  ui::List list;
  const auto row=[&](int index){
    if(index<optionCount) return optionRow(S_launcher[index]);
    ui::Row item; item.kind=ui::Row::Opens;
    item.label=tr(index==updateRow?"Check for Updates":"SteamGridDB API key");
    item.value=index==updateRow?launcherUpdateStatusText():
               tr(storeGet(g_global,"Wrapper/SteamGridDBKey","")[0]?"Configured":"Not configured");
    return item;
  };
  SDL_FRect button{};
  const PageScope page([&]{
    const SDL_FRect panel=drawPageFrame(uiText("Launcher"));
    constexpr float buttonHeight=58,statusHeight=34;
    list.Layout({panel.x,panel.y,panel.w,panel.h-buttonHeight-statusHeight-20},keyRow+1);
    drawRows(list,sel,row);
    const SDL_FRect &rows=list.PanelRect();
    const float width=std::min(500.f,panel.w-40);
    button={panel.x+(panel.w-width)/2,rows.y+rows.h+20,width,buttonHeight};
    const bool selected=sel==updateRow&&!(g_rail&&g_rail->focused);
    ui::Round(button,14,ui::TILE);
    ui::Button(button,tr("Check for Updates"),selected);
    ui::Line({panel.x,button.y+buttonHeight+6,panel.w,statusHeight-6},launcherUpdateStatusText(),17,selected?ui::INK:ui::SOFT,0);
  });
  for(;;){
    if(!beginUiFrame()||railLeaving()){ finish(); return; }
    SDL_Event event; navRepeat();
    while(pollUiEvent(event)){
      const RowInput input=rowInput(event,list,count,sel,row);
      if(input.kind==RowInput::Back){ finish(); return; }
      const bool onOption=sel<optionCount;
      if(input.kind==RowInput::Button&&input.value==UPDATE_BUTTON_TAP){
        sel=updateRow;
        uiAudioPlay(UiSound::Confirm);
        runUpdateScreen();
      }
      else if(input.kind==RowInput::Step&&onOption){ optAdjust(S_launcher[sel],input.value); applyChange(); }
      else if(input.kind==RowInput::Choose){
        if(sel==updateRow) runUpdateScreen();
        else if(sel==keyRow){
          char key[192];
          const std::string current=storeGet(g_global,"Wrapper/SteamGridDBKey","");
          if(promptTextMode(tr("SteamGridDB API key"),current.c_str(),key,sizeof(key),true,true)){
            storeSet(g_global,"Wrapper/SteamGridDBKey",trim(key).c_str());
            storeSave(g_global,LAUNCHER_INI);
          }
        }
        else { optActivate(S_launcher[sel],list.RowRect(sel)); applyChange(); }
      } else if(input.kind==RowInput::Button&&input.value==BTN_X){
        if(onOption) showOptionHelp("Launcher",S_launcher[sel],"Launcher setting");
        else if(sel==keyRow) showHelpCard("Launcher","SteamGridDB API key","Online account",
          "Stores the API key used to search and download game covers and shortcut icons. Select this row again to replace an incorrect key.",nullptr,"Launcher setting");
        else showHelpCard("Launcher","Check for Updates","Launcher updates",
                          "Checks the latest published DrasticDS_nx release, displays its notes, verifies the downloaded NRO, and safely replaces this launcher.",
                          nullptr,"Launcher action");
      } else if(input.kind==RowInput::Button&&input.value==BTN_Y&&onOption&&resetOption(S_launcher[sel])){
        applyChange();
        toastStatic("Setting reset to default");
      } else if(input.kind==RowInput::Button&&input.value==BTN_Y&&sel==keyRow){
        storeRemove(g_global,"Wrapper/SteamGridDBKey");storeSave(g_global,LAUNCHER_INI);
        toastStatic("Setting reset to default");
      }
    }
    g_page();
    if(sel<optionCount) drawPageHints(optionHints(S_launcher[sel]));
    else if(sel==keyRow&&storeGet(g_global,"Wrapper/SteamGridDBKey","")[0])
      drawPageHints({{"A","Open"},{"X","Info"},{"Y","Reset"},{"B","Back"}});
    else drawPageHints({{"A","Open"},{"X","Info"},{"B","Back"}});
    g_footHits.push_back({button,UPDATE_BUTTON_TAP});
    drawFadeIn(); presentUi(); waitForNextUiFrame();
  }
}

static std::string installedReleaseTag() {
  const std::string built=LauncherUpdate_BuiltReleaseTag();
#if defined(DRASTIC_NX_UPDATE_TEST)
  return built;
#else
  const std::string stored=storeGet(g_global,"Wrapper/InstalledReleaseTag","");
  if(stored.empty()) return built;
  return LauncherUpdate_IsNewer(stored,built)?stored:built;
#endif
}

static std::string cleanReleaseNotes(const std::string &notes) {
  std::string text;
  for(char value:notes) if(value!='\r') text+=value=='\t'||((unsigned char)value<0x20&&value!='\n')?' ':value;
  while(!text.empty()&&(text.back()=='\n'||text.back()==' ')) text.pop_back();
  return text;
}

static void requestLauncherExitAfterUpdate() {
  g_exitRequested=true;
}

static void runUpdateScreen() {
  if(g_launcherNroPath.empty()){
    modalMessageStatic("Update check unavailable",{
      "Could not determine the current launcher NRO path.",
      "Launch DrasticDS.nro directly from the SD card and try again."
    });
    return;
  }
  if(!g_griddbReady){
    modalMessageStatic("Update check unavailable",{
      "The launcher could not initialize its network connection.",
      "Check the connection and try again."
    });
    return;
  }
  LauncherUpdateSnapshot initial=LauncherUpdate_GetSnapshot();
  if(initial.state==LauncherUpdateState::Idle)
    LauncherUpdate_StartCheck(installedReleaseTag());

  const SettingsPage open;
  int scroll=0;
  bool cancelRequested=false,installedSaved=false;
  beginScreenFx();
  for(;;){
    if(!beginUiFrame()){
      LauncherUpdate_Cancel();
      return;
    }
    LauncherUpdateSnapshot snapshot=LauncherUpdate_GetSnapshot();
    if(snapshot.state==LauncherUpdateState::ReadyToInstall){
      if(g_romfsReady){ romfsExit(); g_romfsReady=false; }
      LauncherUpdate_InstallDownloaded(g_launcherNroPath);
      snapshot=LauncherUpdate_GetSnapshot();
      if(snapshot.state==LauncherUpdateState::Error&&!g_romfsReady&&R_SUCCEEDED(romfsInit()))
        g_romfsReady=true;
    }
    if(snapshot.state==LauncherUpdateState::Installed&&!installedSaved){
      storeSet(g_global,"Wrapper/InstalledReleaseTag",snapshot.release.tag.c_str());
      storeSave(g_global,LAUNCHER_INI);
      g_updateNoticeTag.clear();
      installedSaved=true;
    }

    const SDL_FRect panel=pagePanel();
    const float bodyX=panel.x+30,bodyY=panel.y+76,bodyWidth=panel.w-60;
    const bool downloading=snapshot.state==LauncherUpdateState::Downloading;
    const float lineHeight=ui::LineHeight(18);
    const int visibleLines=(int)((panel.y+panel.h-(downloading?84:24)-bodyY)/lineHeight);
    const auto wrappedLines=ui::Wrap(snapshot.release.notes.empty()?uiText("No release notes were provided."):
                                     cleanReleaseNotes(snapshot.release.notes),bodyWidth-20,18);
    const int maxScroll=std::max(0,(int)wrappedLines.size()-visibleLines);
    scroll=std::max(0,std::min(scroll,maxScroll));

    SDL_Event event;
    navRepeat();
    while(pollUiEvent(event)){
      pumpStick(event);
      int tx=0,ty=0; TouchKind touch=touchFeed(event,&tx,&ty);
      if(touch==TOUCH_SCROLL_UP) scroll=std::min(maxScroll,scroll+std::max(1,g_touchScrollSteps));
      else if(touch==TOUCH_SCROLL_DOWN) scroll=std::max(0,scroll-std::max(1,g_touchScrollSteps));
      else if(touch==TOUCH_TAP&&ty<ui::TOP-8&&!downloading&&snapshot.state!=LauncherUpdateState::Installed) return;
      if(event.type!=SDL_CONTROLLERBUTTONDOWN) continue;
      if(event.cbutton.button==SDL_CONTROLLER_BUTTON_DPAD_UP) scroll=std::max(0,scroll-1);
      else if(event.cbutton.button==SDL_CONTROLLER_BUTTON_DPAD_DOWN) scroll=std::min(maxScroll,scroll+1);
      else if(event.cbutton.button==SDL_CONTROLLER_BUTTON_LEFTSHOULDER) scroll=std::max(0,scroll-visibleLines);
      else if(event.cbutton.button==SDL_CONTROLLER_BUTTON_RIGHTSHOULDER) scroll=std::min(maxScroll,scroll+visibleLines);
      else if(event.cbutton.button==BTN_CANCEL){
        if(snapshot.state==LauncherUpdateState::Downloading){ LauncherUpdate_Cancel(); cancelRequested=true; }
        else if(snapshot.state!=LauncherUpdateState::Installed) return;
      } else if(event.cbutton.button==BTN_CONFIRM){
        if(snapshot.state==LauncherUpdateState::UpdateAvailable){
          if(LauncherUpdate_StartDownload(g_launcherNroPath)) cancelRequested=false;
        } else if(snapshot.state==LauncherUpdateState::Error||snapshot.state==LauncherUpdateState::Cancelled){
          cancelRequested=false;
          LauncherUpdate_StartCheck(installedReleaseTag());
        } else if(snapshot.state==LauncherUpdateState::Installed){
          requestLauncherExitAfterUpdate();
          return;
        }
      }
    }

    snapshot=LauncherUpdate_GetSnapshot();
    drawPageFrame(uiText("Drastic DS Update"),{},uiText("Installed")+" "+installedReleaseTag());
    ui::Round(panel,22,ui::TILE);
    std::string status;
    switch(snapshot.state){
      case LauncherUpdateState::Idle: status=tr("Ready to check for updates"); break;
      case LauncherUpdateState::Checking: status=tr("Checking GitHub for the latest release..."); break;
      case LauncherUpdateState::UpdateAvailable: status="Drastic DS "+snapshot.release.tag+" "+tr("available"); break;
      case LauncherUpdateState::UpToDate: status=tr("Up to date"); break;
      case LauncherUpdateState::Downloading:
        status=cancelRequested?uiText("Cancelling..."):uiText("Downloading")+" "+snapshot.release.assetName; break;
      case LauncherUpdateState::ReadyToInstall: status=tr("Ready to install"); break;
      case LauncherUpdateState::Installing: status=tr("Installing..."); break;
      case LauncherUpdateState::Installed: status=tr("Update installed. Start Drastic DS again to use it."); break;
      case LauncherUpdateState::Cancelled: status=tr("Cancelled"); break;
      case LauncherUpdateState::Error: status=snapshot.error.empty()?uiText("Update failed"):snapshot.error; break;
    }
    ui::Line({bodyX,panel.y+20,bodyWidth,40},status,21,
      snapshot.state==LauncherUpdateState::Error?ui::WARNING:ui::BLUE,-1,true,true);
    for(int row=0;row<visibleLines&&scroll+row<(int)wrappedLines.size();row++)
      ui::Line({bodyX,bodyY+row*lineHeight,bodyWidth-20,lineHeight},wrappedLines[scroll+row],18,ui::SOFT);
    if(maxScroll>0){
      const float track=visibleLines*lineHeight,thumb=std::max(24.f,track*visibleLines/wrappedLines.size());
      ui::Round({panel.x+panel.w-14,bodyY+(track-thumb)*scroll/maxScroll,4,thumb},2,ui::ACCENT);
    }

    if(snapshot.state==LauncherUpdateState::Downloading){
      const uint64_t total=snapshot.total?snapshot.total:snapshot.release.assetSize;
      const int percent=total?(int)std::min<uint64_t>(100,snapshot.downloaded*100/total):0;
      const float barY=panel.y+panel.h-34;
      ui::Progress({bodyX,barY,bodyWidth,12},total?(double)snapshot.downloaded/(double)total:0.0);
      char progress[96];
      snprintf(progress,sizeof(progress),"%d%%  -  %.1f / %.1f MiB",percent,
        snapshot.downloaded/(1024.0*1024.0),total/(1024.0*1024.0));
      ui::Line({bodyX,barY-36,bodyWidth,28},progress,18,ui::SOFT,0);
      drawFooterHints({{"B","Cancel"}});
    } else {
      // A changes meaning with the state and is absent where it does nothing;
      // B is deliberately dead once the update is installed.
      std::vector<FootItem> hints;
      if(snapshot.state==LauncherUpdateState::UpdateAvailable) hints.push_back({"A","Download"});
      else if(snapshot.state==LauncherUpdateState::Error||
              snapshot.state==LauncherUpdateState::Cancelled) hints.push_back({"A","Retry"});
      else if(snapshot.state==LauncherUpdateState::Installed) hints.push_back({"A","Exit Drastic DS"});
      if(snapshot.state!=LauncherUpdateState::Installed) hints.push_back({"B","Back"});
      drawFooterHints(hints);
    }
    drawFadeIn();
    presentUi();
    waitForNextUiFrame();
  }
}

static void pollUpdateNotification() {
  const LauncherUpdateSnapshot snapshot=LauncherUpdate_GetSnapshot();
  if(snapshot.state==LauncherUpdateState::UpdateAvailable&&!snapshot.release.tag.empty()&&
     snapshot.release.tag!=g_updateNotifiedTag){
    g_updateNotifiedTag=snapshot.release.tag;
    g_updateNoticeTag=snapshot.release.tag;
    g_updateNoticeUntil=SDL_GetTicks()+9000;
  }
}

static void drawUpdateNotification() {
  if(g_updateNoticeTag.empty()||SDL_TICKS_PASSED(SDL_GetTicks(),g_updateNoticeUntil)){
    g_updateNoticeTag.clear();
    return;
  }
  const SDL_FRect box{SW-ui::Margin()-560,SH-footerHeight()-104,560,88};
  ui::Shadow(box,22);
  ui::Round(box,22,ui::POPUP);
  ui::Symbol(ui::Icon::Download,box.x+42,box.y+box.h/2,36,ui::GREEN);
  ui::Line({box.x+78,box.y+12,box.w-100,34},"Drastic DS "+g_updateNoticeTag,21,ui::INK,-1,true,true);
  ui::Line({box.x+78,box.y+44,box.w-100,28},tr("Open Settings > Launcher > Check for Updates"),17,ui::SOFT,-1,true);
}

static void gameSourcesScreen() {
  int sel=0;
  const SettingsPage open;
  auto sources=loadGameSources();
  const auto row=[&](int index){
    ui::Row item;
    if(index==0){ item.label=tr("Add game folder"); item.icon=ui::Icon::Plus; }
    else { item.label=sources[index-1]; item.icon=ui::Icon::Folder; item.kind=ui::Row::Opens; }
    return item;
  };
  ui::List list;
  const PageScope page([&]{
    const SDL_FRect panel=drawPageFrame(uiText("Game folders"),{},g_launcherPortrait?"":tr("All folders are scanned by Drastic DS"));
    list.Layout(panel,1+(int)sources.size(),{{0,""},{1,""}},g_rail!=nullptr);
    drawRows(list,sel,row);
  });
  for(;;){
    if(!beginUiFrame()||railLeaving()) return;
    SDL_Event event; navRepeat();
    bool rebuild=false;
    while(!rebuild&&pollUiEvent(event)){
      const RowInput input=rowInput(event,list,1+(int)sources.size(),sel,row);
      if(input.kind==RowInput::Back) return;
      if(input.kind!=RowInput::Choose) continue;
      if(sel==0){
        if(sources.size()>=16){ toastStatic("Maximum of 16 game folders"); continue; }
        std::string selected=browseFolder({});
        if(!selected.empty()){
          std::string identity=pathIdentity(selected);
          if(std::any_of(sources.begin(),sources.end(),[&](const std::string &path){ return pathIdentity(path)==identity; })){
            toastStatic("Folder already added");
          } else {
            ensureSavedPathMountedAtStartup(selected); sources.push_back(selected); saveGameSources(sources); g_rescanAfterSettings=true; sel=(int)sources.size();
          }
          rebuild=true;
        }
      } else {
        const char *actions[]={"Change folder","Move up","Move down","Remove"};
        const int action=dropdown(list.RowRect(sel),actions,4,-1,true); const size_t index=(size_t)(sel-1);
        if(action==0){
          std::string selected=browseFolder(sources[index]);
          if(!selected.empty()){
            std::string identity=pathIdentity(selected); bool duplicate=false;
            for(size_t i=0;i<sources.size();i++) if(i!=index&&pathIdentity(sources[i])==identity) duplicate=true;
            if(duplicate) toastStatic("Folder already added");
            else { ensureSavedPathMountedAtStartup(selected); sources[index]=selected; saveGameSources(sources); g_rescanAfterSettings=true; }
            rebuild=true;
          }
        } else if(action==1&&index>0){ std::swap(sources[index],sources[index-1]); saveGameSources(sources); sel--; g_rescanAfterSettings=true; rebuild=true; }
        else if(action==2&&index+1<sources.size()){ std::swap(sources[index],sources[index+1]); saveGameSources(sources); sel++; g_rescanAfterSettings=true; rebuild=true; }
        else if(action==3&&confirmBox(tr("Remove game folder?"),{sources[index],"",tr("No files will be deleted.")},"Remove")){
          sources.erase(sources.begin()+index); saveGameSources(sources); sel=std::max(0,sel-1); g_rescanAfterSettings=true; rebuild=true;
        }
      }
    }
    if(rebuild){ sources=loadGameSources(); sel=std::clamp(sel,0,(int)sources.size()); }
    g_page();
    drawPageHints({{"A","Select"},{"B","Back"}});
    drawFadeIn(); presentUi(); waitForNextUiFrame();
  }
}

static void libraryStorageScreen() {
  static int sel=0;
  enum { FOLDERS,FILES,SHARES,COVERS,ROW_COUNT };
  size_t missing=0;
  const auto countMissing=[&]{
    const auto files=listCoverFiles();
    missing=std::count_if(g_games.begin(),g_games.end(),[&](const Game &game){
      const std::string background=foldedKey(backgroundPath(game).substr(strlen(COVERS_DIR)+1));
      return !hasCoverFile(game,files)||(!files.count(background)&&
        strcmp(storeGet(g_global,artworkKey(game,"BackgroundMissing").c_str(),"false"),"true"));
    });
  };
  countMissing();
  const SettingsPage open;
  const auto row=[&](int index){
    static const char *labels[ROW_COUNT]={"Game folders","File manager","SMB network shares","Download covers"};
    static const ui::Icon icons[ROW_COUNT]={ui::Icon::Folder,ui::Icon::File,ui::Icon::Network,ui::Icon::Download};
    ui::Row item;
    item.label=tr(labels[index]); item.icon=icons[index]; item.kind=ui::Row::Opens;
    if(index==FOLDERS){
      const size_t folders=loadGameSources().size();
      item.value=std::to_string(folders)+" "+tr(folders==1?"folder":"folders");
    } else if(index==FILES) item.value="SD / USB / SMB";
    else if(index==SHARES){
      const auto shares=loadSmbSharesFromStore();
      const auto mounted=std::count_if(shares.begin(),shares.end(),[](const auto &share){ return SwitchStorage::IsSmbMounted(share.id); });
      item.value=std::to_string(mounted)+" / "+std::to_string(shares.size())+" "+tr("connected");
    } else item.value=missing?std::to_string(missing)+" "+tr("missing"):tr("Complete");
    return item;
  };
  ui::List list;
  const PageScope page([&]{
    list.Layout(drawPageFrame(uiText("Library & storage")),ROW_COUNT,{},g_rail!=nullptr);
    drawRows(list,sel,row);
  });
  for(;;){
    if(!beginUiFrame()||railLeaving()) return;
    SDL_Event event; navRepeat();
    while(pollUiEvent(event)){
      const RowInput input=rowInput(event,list,ROW_COUNT,sel,row);
      if(input.kind==RowInput::Back) return;
      if(input.kind==RowInput::Choose){
        if(sel==FOLDERS) gameSourcesScreen();
        else if(sel==FILES) runFileManager();
        else if(sel==SHARES) networkSharesScreen();
        else downloadAllCovers();
        if(railLeaving()) return;
        countMissing();
      } else if(input.kind==RowInput::Button&&input.value==BTN_X){
        if(sel==COVERS) showHelpCard("Library & storage","Download covers","Online artwork",
          "Downloads missing covers and Classic backgrounds from SteamGridDB. Existing local artwork is kept.",nullptr,"Launcher action");
      }
    }
    g_page();
    std::vector<FootItem> hints{{"A","Open"}};
    if(sel==COVERS) hints.push_back({"X","Info"});
    hints.push_back({"B","Back"});
    drawPageHints(hints);
    drawFadeIn(); presentUi(); waitForNextUiFrame();
  }
}

static void retroAchievementsSignIn() {
  if(!g_griddbReady){
    modalMessageStatic("RetroAchievements",{"The network service is unavailable.","Check the Switch internet connection and try again."});
    return;
  }
  char username[96]{},password[192]{};
  const std::string previous=storeGet(g_global,"Achievements/Username","");
  if(!promptTextMode(tr("RetroAchievements username"),previous.c_str(),username,sizeof(username),false,false,
                     "Sign in to enable Casual achievements.","Username")) return;
  RetroAchievementsLoginResponse response;
  RetroAchievementsLoginResult result=RetroAchievementsLoginResult::Cancelled;
  if(promptTextMode(tr("RetroAchievements password"),"",password,sizeof(password),true,false,
                    "Only a token is stored, never the password.","Password")){
    std::atomic_bool cancel{false};
    runBusyTask("RetroAchievements",uiText("Signing in to RetroAchievements..."),
                [&]{ result=retroAchievementsLoginWithPassword(trim(username),password,response,cancel); },&cancel);
  }
  retroAchievementsClearSecret(password,sizeof(password));
  if(result==RetroAchievementsLoginResult::Cancelled) return;
  if(result==RetroAchievementsLoginResult::Success&&
     (response.username+response.token).find_first_of("\r\n")!=std::string::npos){
    result=RetroAchievementsLoginResult::InvalidResponse;
    response.error="RetroAchievements returned an invalid login response.";
  }
  if(result!=RetroAchievementsLoginResult::Success){
    modalMessage(tr("RetroAchievements sign-in failed"),{uiText(response.error.c_str())});
    return;
  }
  storeSet(g_global,"Achievements/Username",response.username.c_str());
  storeSet(g_global,"Achievements/Token",response.token.c_str());
  storeSet(g_global,"Achievements/Enabled","true");
  if(!saveRetroAchievementsSettings()){
    modalMessageStatic("RetroAchievements",{"Signed in, but the settings could not be saved."});
    return;
  }
  modalMessage(tr("RetroAchievements"),{uiText("Signed in as ")+response.username+".",
               uiText("Achievements will activate the next time a game starts.")});
}

static void retroAchievementsScreen() {
  enum { RA_ENABLED,RA_NOTIFICATIONS,RA_INDICATORS,RA_LEADERBOARDS,RA_ENCORE,RA_SIGN_IN,RA_SIGN_OUT,RA_ROW_COUNT };
  static const char *labels[]={"Achievements","Notifications","Progress and challenge indicators","Leaderboards","Encore mode",
                               "Sign in","Sign out"};
  static const char *help[]={
    "Unlocks achievements while you play. They are in Casual mode, as the emulator has savestates and cheats. Requires a RetroAchievements account and an internet connection.",
    "Shows a pop-up when a game's achievements are loaded, when you unlock one, and when the connection to the server is lost.",
    "Shows how far an achievement is when it makes progress, and the challenges that are running.",
    "Shows when a leaderboard attempt starts, fails or ends, and its result. The server takes no scores in Casual mode, so none are sent.",
    "Lets you earn achievements again that you have already unlocked."};
  static int sel=0;
  const SettingsPage open;
  const auto isOn=[&](int index){ return !strcmp(storeGet(g_global,RA_SWITCHES[index][0],RA_SWITCHES[index][1]),"true"); };
  const auto row=[&](int index){
    const bool loggedIn=retroAchievementsLoggedIn();
    ui::Row item;
    item.label=tr(index==RA_SIGN_IN&&loggedIn?"Change account":labels[index]);
    if(index<=RA_ENCORE){ item.kind=ui::Row::Toggle; item.on=isOn(index)&&(index!=RA_ENABLED||loggedIn); }
    else if(index==RA_SIGN_IN){ item.kind=ui::Row::Opens; item.value=loggedIn?storeGet(g_global,"Achievements/Username",""):tr("Not signed in"); }
    else item.enabled=loggedIn;
    return item;
  };
  const auto activate=[&]{
    if(sel==RA_SIGN_IN||(sel==RA_ENABLED&&!retroAchievementsLoggedIn())) retroAchievementsSignIn();
    else if(sel<=RA_ENCORE){ storeSet(g_global,RA_SWITCHES[sel][0],isOn(sel)?"false":"true"); saveRetroAchievementsSettings(); }
    else if(confirmBoxStatic("Sign out of RetroAchievements?",{
              "The saved account token will be removed.","Achievements will be disabled."},"Sign out")){
      for(const char *key:{"Achievements/Enabled","Achievements/Username","Achievements/Token"}) storeRemove(g_global,key);
      saveRetroAchievementsSettings();
      sel=RA_SIGN_IN;
    }
  };
  ui::List list;
  const PageScope page([&]{
    list.Layout(drawPageFrame(uiText("RetroAchievements")),RA_ROW_COUNT,{{0,""},{RA_SIGN_IN,tr("Account")}},g_rail!=nullptr);
    drawRows(list,sel,row);
  });
  for(;;){
    if(!beginUiFrame()||railLeaving()) return;
    SDL_Event event; navRepeat();
    while(pollUiEvent(event)){
      const RowInput input=rowInput(event,list,RA_ROW_COUNT,sel,row);
      if(input.kind==RowInput::Back) return;
      if(input.kind==RowInput::Choose) activate();
      else if(input.kind==RowInput::Button&&input.value==BTN_X&&sel<=RA_ENCORE)
        showHelpCard("RetroAchievements",labels[sel],"Online achievements",help[sel],
                     tr(row(sel).on?"On":"Off"),"Global settings");
    }
    g_page();
    if(sel<=RA_ENCORE) drawPageHints({{"A","Change"},{"X","Info"},{"B","Back"}});
    else drawPageHints({{"A","Select"},{"B","Back"}});
    drawFadeIn(); presentUi(); waitForNextUiFrame();
  }
}

static void runSettingsRoot(SDL_GameController *pad, const char *ctx) {
  struct Page { ui::Icon icon; const char *label; int screen; std::function<void()> open; };
  const bool global=!(ctx&&*ctx);
  static const ui::Icon icons[SCR_COUNT]={ui::Icon::Display,ui::Icon::Image,ui::Icon::Frames,ui::Icon::Sound,ui::Icon::System,
                                          ui::Icon::Clock,ui::Icon::Cheats,ui::Icon::Pad,ui::Icon::Players};
  std::vector<Page> pages;
  if(global){
    pages.push_back({ui::Icon::Brush,"Launcher",-1,launcherSettingsScreen});
    pages.push_back({ui::Icon::Folder,"Library & storage",-1,libraryStorageScreen});
    pages.push_back({ui::Icon::Cup,"RetroAchievements",-1,retroAchievementsScreen});
  }
  for(int screen:{SCR_FRAMEGEN,SCR_EMU,SCR_GRAPHICS,SCR_AUDIO,SCR_NETWORK,SCR_CONTROLLER})
    pages.push_back({icons[screen],g_screens[screen].title,screen,[=]{ runSettings(screen,pad,ctx); }});
  static int savedSelection[2]={};
  int &saved=savedSelection[global?0:1];
  Rail rail;
  for(const Page &page:pages) rail.categories.push_back({page.icon,page.label});
  rail.detail=global?"Global settings":ctx;
  rail.selected=std::clamp(saved,0,(int)pages.size()-1);
  rail.info=[&](int index){
    const Page &page=pages[index];
    if(page.screen>=0)
      showHelpCard(global?"Settings":"Game settings",page.label,"Settings category",settingsScreenDescription(page.screen),
                   nullptr,global?"Global settings":"Per-game overrides");
    else if(page.icon==ui::Icon::Brush)
      showHelpCard("Settings",page.label,"Launcher appearance",
                   "Changes the SDL launcher's orientation, library grid, labels, animations, and sounds.",
                   nullptr,"Settings category");
    else if(page.icon==ui::Icon::Cup)
      showHelpCard("Settings",page.label,"Online achievements",
                   "Signs in to RetroAchievements and controls Casual achievements, their notifications and indicators. Account credentials are stored as a reusable token after sign-in.",
                   nullptr,"Settings category");
    else
      showHelpCard("Settings",page.label,"Game and file management",
                   "Manages game folders, local or removable storage, files, and SMB network shares used by the launcher.",
                   nullptr,"Settings category");
  };
  beginScreenFx();
  g_rail=&rail;
  while(!g_exitRequested){
    rail.jump=-1;
    pages[rail.selected].open();
    if(rail.jump<0||rail.left) break;
    rail.selected=rail.jump;
  }
  saved=rail.selected;
  g_rail=nullptr;
  beginScreenFx();
}

static void toast(const char *msg) {
  g_toastMessage=msg?msg:"";
  g_toastUntil=g_toastMessage.empty()?0:SDL_GetTicks()+1800;
  wakeUiFromWorker(0x544f4153);
}
static void toastStatic(const char *msg) { toast(tr(msg)); }

static void drawPendingToast() {
  if(g_toastMessage.empty()) return;
  if(SDL_TICKS_PASSED(SDL_GetTicks(),g_toastUntil)){
    g_toastMessage.clear();g_toastUntil=0;return;
  }
  const float width=std::min(SW-160.f,ui::TextWidth(g_toastMessage,20)+64);
  const SDL_FRect box{(SW-width)/2,SH-footerHeight()-74,width,56};
  ui::Shadow(box,28);
  ui::Round(box,28,ui::POPUP);
  ui::Line({box.x+32,box.y,box.w-62,box.h},g_toastMessage,20,ui::INK,0,true);
}

// Boot progress: the launcher cannot pump events yet, so this just paints the
// logo and the current step and presents it.
static void bootStatus(const char *step){
  clearUiBackground();
  int width=0,height=0;
  if(g_logo&&SDL_QueryTexture(g_logo,nullptr,nullptr,&width,&height)==0&&height>0){
    const float shown=width*150.f/height;
    ui::Picture(g_logo,{(SW-shown)/2,SH/2-150.f,shown,150},18,true);
  }
  ui::Line({ui::Margin(),SH/2+30.f,SW-ui::Margin()*2,44},tr(step),25,ui::INK,0);
  presentUi();
}

static void drawPopupPage(){
  if(g_page) g_page();
  else { clearUiBackground(); fillRect(0,0,SW,SH,{6,11,21,110}); }
}

// Lines are joined, with an empty one for a gap.
static std::string joinLines(const std::vector<std::string> &lines){
  std::string text;
  for(const std::string &line:lines) text+=(text.empty()?"":"\n")+line;
  while(!text.empty()&&text.back()=='\n') text.pop_back();
  return text;
}

static void modalMessage(const char *title, const std::vector<std::string> &lines) {
  constexpr float inset=28;
  const float width=ui::PopupWidth(800);
  const std::string heading=title?title:"";
  const auto text=ui::Wrap(joinLines(lines),width-inset*2,20);
  const int visible=std::min(12,(int)text.size()),last=(int)text.size()-visible;
  const float lineHeight=ui::LineHeight(20)+2;
  int top=0;
  // Only what the popup shows can be tapped.
  g_footHits.clear();
  for (;;) {
    if(!beginUiFrame()) return;
    SDL_Event e;
    navRepeat();
    while (pollUiEvent(e)) {
      pumpStick(e);
      int tx=0,ty=0;
      const TouchKind touch=touchFeed(e,&tx,&ty);
      if(touch==TOUCH_TAP) return;
      if(touch==TOUCH_SCROLL_UP||touch==TOUCH_SCROLL_DOWN) top+=(touch==TOUCH_SCROLL_UP?1:-1)*g_touchScrollSteps;
      if (e.type == SDL_CONTROLLERBUTTONDOWN) {
        if(e.cbutton.button == BTN_CONFIRM || e.cbutton.button == BTN_CANCEL) return;
        if(e.cbutton.button==SDL_CONTROLLER_BUTTON_DPAD_DOWN) top++;
        if(e.cbutton.button==SDL_CONTROLLER_BUTTON_DPAD_UP) top--;
      }
      top=std::clamp(top,0,last);
    }
    drawPopupPage();
    const SDL_FRect box=ui::Popup(width,92+visible*lineHeight+20);
    ui::Line({box.x+inset,box.y+22,box.w-inset*2,40},heading,25,ui::INK,-1,true,true);
    for(int line=0;line<visible;line++)
      ui::Line({box.x+inset,box.y+78+line*lineHeight,box.w-inset*2,lineHeight},text[top+line],20,ui::SOFT);
    if(last){
      const float track=visible*lineHeight,thumb=std::max(24.f,track*visible/text.size());
      ui::Round({box.x+box.w-14,box.y+80+(track-thumb)*top/last,4,thumb},2,ui::ACCENT);
    }
    drawFooterHints({{"A","Continue"}});
    presentUi(); waitForNextUiFrame();
  }
}

static std::vector<std::string> translatedLines(std::initializer_list<const char*> lines){
  std::vector<std::string> translated;
  for(const char *line:lines) translated.push_back(uiText(line));
  return translated;
}
static void modalMessageStatic(const char *title,std::initializer_list<const char*> lines){
  modalMessage(tr(title),translatedLines(lines));
}

static bool confirmBox(const char *title, const std::vector<std::string> &lines,const char *danger) {
  constexpr float inset=26,buttonHeight=56;
  const float width=ui::PopupWidth(620),buttonWidth=(width-inset*2-12)/2;
  const std::string heading=title?title:"";
  const auto text=ui::Wrap(joinLines(lines),width-inset*2,20);
  const int count=std::min(9,(int)text.size());
  const float lineHeight=ui::LineHeight(20)+2,height=92+count*lineHeight+18+buttonHeight+inset;
  const SDL_FRect box=ui::PopupRect(width,height);
  const SDL_FRect no{box.x+inset,box.y+height-buttonHeight-inset,buttonWidth,buttonHeight};
  const SDL_FRect yes{no.x+buttonWidth+12,no.y,buttonWidth,buttonHeight};
  bool choice=danger==nullptr;
  g_footHits.clear();
  for(;;){
    if(!beginUiFrame()) return false;
    SDL_Event e;
    navRepeat();
    while(pollUiEvent(e)){
      pumpStick(e);
      int tx=0,ty=0;
      if(touchFeed(e,&tx,&ty)==TOUCH_TAP){
        if(ui::Contains(yes,(float)tx,(float)ty)) return true;
        if(ui::Contains(no,(float)tx,(float)ty)) return false;
      }
      if(e.type==SDL_CONTROLLERBUTTONDOWN){
        if(e.cbutton.button==BTN_CONFIRM) return choice;
        if(e.cbutton.button==BTN_CANCEL) return false;
        if(e.cbutton.button==SDL_CONTROLLER_BUTTON_DPAD_LEFT) choice=false;
        if(e.cbutton.button==SDL_CONTROLLER_BUTTON_DPAD_RIGHT) choice=true;
      }
    }
    drawPopupPage();
    ui::Popup(width,height);
    ui::Line({box.x+inset,box.y+22,width-inset*2,40},heading,25,ui::INK,-1,true,true);
    for(int line=0;line<count;line++)
      ui::Line({box.x+inset,box.y+78+line*lineHeight,width-inset*2,lineHeight},text[line],20,ui::SOFT);
    ui::Button(no,tr(danger?"Cancel":"No"),!choice);
    ui::Button(yes,tr(danger?danger:"Yes"),choice,danger?ui::RED:ui::INK);
    drawFooterHints({{"A","Select"},{"B","Back"}});
    presentUi(); waitForNextUiFrame();
  }
}

static bool confirmBoxStatic(const char *title,std::initializer_list<const char*> lines,const char *danger){
  return confirmBox(tr(title),translatedLines(lines),danger);
}

static bool bundledResourcesPresent() {
  const std::string system=SYSTEM_DIR;
  return regularFileExists(system + "/game_database.xml") &&
         regularFileExists(system + "/usrcheat.dat");
}

static bool supersededBundledCheatDatabase(const std::string &path) {
  struct stat status{};
  if(stat(path.c_str(),&status)!=0||!S_ISREG(status.st_mode)) return false;
  unsigned char header[96]={};
  FILE *file=fopen(path.c_str(),"rb");
  if(!file) return false;
  const bool valid=fread(header,1,sizeof(header),file)==sizeof(header);
  fclose(file);
  if(!valid||memcmp(header,"R4 CheatCode",12)) return false;
  static const char legacyName[]="CMP NDS Cheat Database 220713";
  if(status.st_size==13739796&&
     !memcmp(header+16,legacyName,sizeof(legacyName)-1)) return true;
  static const char incompatibleName[]=
      "DeadSkullzJr's NDS(i) Cheat Database (20250812)";
  static const unsigned char emptyEncoding[4]={0,0,0,0};
  return status.st_size==55503268&&
         !memcmp(header+16,incompatibleName,sizeof(incompatibleName)-1)&&
         !memcmp(header+0x4c,emptyEncoding,sizeof(emptyEncoding));
}

static bool userSystemFilesPresent() {
  const std::string system=SYSTEM_DIR;
  const bool arm7=regularFileExists(system + "/nds_bios_arm7.bin") ||
                  regularFileExists(system + "/drastic_bios_arm7.bin");
  const bool arm9=regularFileExists(system + "/nds_bios_arm9.bin") ||
                  regularFileExists(system + "/drastic_bios_arm9.bin");
  const bool firmware=regularFileExists(system + "/nds_firmware_modified.bin") ||
                      regularFileExists(system + "/nds_firmware.bin");
  return arm7&&arm9&&firmware;
}

static SDL_Texture *loadScaledTexture(const std::string &path,int width,int height,bool preserveAspect) {
  if(width<1||height<1) return nullptr;
  // Callers size in 720p logical units, but this is a *decode* target: sizing
  // it in logical units would decode covers and icons at 2/3 resolution when
  // docked and then upscale them.  Draw rects stay in logical units.
  const int pixelWidth=std::max(1,(int)std::lround(width*g_uiScale));
  const int pixelHeight=std::max(1,(int)std::lround(height*g_uiScale));
  SDL_Surface *source=IMG_Load(path.c_str());
  if(!source) return nullptr;
  SDL_Rect fitted=preserveAspect?fitArtworkRect(source->w,source->h,{0,0,pixelWidth,pixelHeight}):SDL_Rect{0,0,pixelWidth,pixelHeight};
  SDL_Surface *scaled=SDL_CreateRGBSurfaceWithFormat(0,fitted.w,fitted.h,32,
                                                     SDL_PIXELFORMAT_RGBA32);
  if(!scaled){ SDL_FreeSurface(source); return nullptr; }
  SDL_BlendMode blend=SDL_BLENDMODE_NONE;
  SDL_GetSurfaceBlendMode(source,&blend);
  SDL_SetSurfaceBlendMode(source,SDL_BLENDMODE_NONE);
  bool ok=SDL_BlitScaled(source,nullptr,scaled,nullptr)==0;
  SDL_SetSurfaceBlendMode(source,blend);
  SDL_FreeSurface(source);
  if(!ok){ SDL_FreeSurface(scaled); return nullptr; }
  SDL_Texture *texture=SDL_CreateTextureFromSurface(g_ren,scaled);
  SDL_FreeSurface(scaled);
  if(texture) SDL_SetTextureBlendMode(texture,SDL_BLENDMODE_BLEND);
  return texture;
}

static const char *gridDbErrorText(int result) {
  if(result==GRIDDB_NO_KEY) return "The SteamGridDB API key was rejected.";
  if(result==GRIDDB_NO_NET) return "Could not connect to SteamGridDB.";
  if(result==GRIDDB_NOT_FOUND) return "No matching artwork was found.";
  return "SteamGridDB returned an unexpected error.";
}

static void runBusyTask(const std::string &title,const std::string &detail,
                        const std::function<void()> &task,std::atomic_bool *cancel){
  std::atomic_bool complete{false};
  std::thread worker([&]{
    task();complete.store(true,std::memory_order_release);wakeUiFromWorker(0x41525457);
  });
  beginScreenFx();
  while(!complete.load(std::memory_order_acquire)){
    if(!beginUiFrame()){
      if(cancel) cancel->store(true,std::memory_order_release);
      break;
    }
    SDL_Event event;
    while(pollUiEvent(event)){
      pumpStick(event);
      int x=0,y=0;
      touchFeed(event,&x,&y);
      if(cancel&&event.type==SDL_CONTROLLERBUTTONDOWN&&event.cbutton.button==BTN_CANCEL)
        cancel->store(true,std::memory_order_release);
    }
    const bool cancelling=cancel&&cancel->load();
    std::string working=tr(cancelling?"Cancelling...":"Working");
    if(!cancelling) working+="...";
    drawStatus(tr(title.c_str()),detail,-1,working);
    if(cancel&&!cancelling) drawFooterHints({{"B","Cancel"}});
    presentUi();waitForNextUiFrame(true,SDL_GetTicks()+60);
  }
  worker.join();
  beginScreenFx();
}

// A picture beside a page's content, or above it on an upright page.
static SDL_FRect artworkPanel(float height=430){ return {ui::Margin(),ui::TOP,g_launcherPortrait?SW-ui::Margin()*2:300,height}; }
static SDL_FRect contentPanel(const SDL_FRect &art){
  const float x=g_launcherPortrait?art.x:art.x+art.w+18,y=g_launcherPortrait?art.y+art.h+18:art.y;
  return {x,y,SW-ui::Margin()-x,SH-y-footerHeight()-22};
}
static void drawArtworkPreview(SDL_Texture *texture,const SDL_FRect &panel,const std::string &missing){
  ui::Round(panel,22,ui::TILE);
  const SDL_FRect picture{panel.x+20,panel.y+20,panel.w-40,panel.h-40};
  ui::Round(picture,12,ui::FAINT);
  if(texture){
    SDL_SetTextureAlphaMod(texture,255);
    SDL_SetTextureColorMod(texture,255,255,255);
    ui::Picture(texture,picture,12,false);
  } else ui::Wrapped(picture.x+10,picture.y+picture.h/2-ui::LineHeight(20),picture.w-20,missing,20,3,ui::SOFT,0);
}
static void drawGamePreview(Game &game,const SDL_FRect &panel){
  g_cover_budget=1; ensureCover(game,true);
  drawArtworkPreview(game.coverIsRomIcon?nullptr:game.cover,panel,game.cover?"":tr("NO COVER"));
  if(!game.coverIsRomIcon) return;
  SDL_SetTextureAlphaMod(game.cover,255);
  SDL_SetTextureColorMod(game.cover,255,255,255);
  drawOnCard(game,{panel.x+20,panel.y+20,panel.w-40,panel.h-40},12);
}

static int chooseCoverArtwork(const std::vector<GridDbArtwork> &artworks,const char *gameName,bool background=false) {
  if(artworks.empty()) return -1;
  const int count=(int)artworks.size();
  SDL_FRect previewPanel=artworkPanel();
  if(background){
    if(!g_launcherPortrait) previewPanel.w=680;
    previewPanel.h=std::round(previewPanel.w*9/16);
  }
  const SDL_FRect area=contentPanel(previewPanel);
  const std::string temporary=std::string(COVERS_DIR)+"/.sgdb-preview.img";
  int sel=0;
  SDL_Texture *preview=nullptr;
  bool previewFailed=false;
  ui::List list;
  const auto row=[&](int index){
    ui::Row item;
    item.label=uiText("Artwork")+" "+std::to_string(index+1);
    if(artworks[index].width>0&&artworks[index].height>0)
      item.value=std::to_string(artworks[index].width)+"x"+std::to_string(artworks[index].height);
    return item;
  };
  const PageScope page([&]{
    drawPageFrame(uiText(background?"Choose background artwork":"Choose cover artwork"),gameName?gameName:"");
    drawArtworkPreview(preview,previewPanel,previewFailed?tr("Preview unavailable"):"");
    list.Layout(area,count);
    list.Draw(sel,row);
  });
  auto releasePreview=[&](){ if(preview) SDL_DestroyTexture(preview); preview=nullptr; remove(temporary.c_str()); };
  auto loadPreview=[&](int index){
    releasePreview(); previewFailed=false;
    const std::string &url=artworks[index].thumbnailUrl.empty()?artworks[index].url:artworks[index].thumbnailUrl;
    std::atomic_bool cancel{false};int result=GRIDDB_ERROR;
    runBusyTask("Loading artwork preview",gameName?gameName:"",
                [&]{result=griddb_download_image(url,temporary,&cancel);},&cancel);
    if(result==GRIDDB_OK) preview=loadScaledTexture(temporary,(int)previewPanel.w-40,(int)previewPanel.h-40,true);
    previewFailed=preview==nullptr; remove(temporary.c_str());
  };
  mkdir(COVERS_DIR,0777);
  loadPreview(0);
  for(;;){
    if(!beginUiFrame()){ releasePreview(); return -1; }
    SDL_Event event; navRepeat();
    while(pollUiEvent(event)){
      const int previous=sel;
      const RowInput input=rowInput(event,list,count,sel,row);
      if(input.kind==RowInput::Back){ releasePreview(); return -1; }
      // A touch only shows the artwork; the button or a second touch takes it.
      if(input.kind==RowInput::Choose&&sel==previous){ releasePreview(); return sel; }
      if(sel!=previous) loadPreview(sel);
    }
    g_page();
    drawFooterHints({{"A","Use artwork"},{"B",background?"Skip background":"Back"}});
    drawFadeIn(); presentUi(); waitForNextUiFrame();
  }
}

static void downloadCover(Game &g,const SDL_FRect &row) {
  std::string key=storeGet(g_global,"Wrapper/SteamGridDBKey","");
  if(key.empty()){
    char buffer[128];
    if(promptText(tr("Enter your free SteamGridDB API key"),"",buffer,sizeof(buffer))){ key=buffer; storeSet(g_global,"Wrapper/SteamGridDBKey",buffer); storeSave(g_global,LAUNCHER_INI); }
    else { toast(tr("A SteamGridDB API key is required")); return; }
  }
  mkdir(COVERS_DIR,0777);
  std::string query=g.title;
  GridDbGameResult selectedGame;
  for(;;){
    std::vector<GridDbGameResult> matches;
    std::atomic_bool cancel{false}; int result=GRIDDB_NO_NET;
    runBusyTask("Searching SteamGridDB",query,[&]{ result=griddb_search_games(key,query,matches,&cancel); },&cancel);
    if(cancel.load(std::memory_order_acquire)) return;
    if(result==GRIDDB_NO_KEY){
      // As in the other ports' launchers: ask for the key again, then search again.
      char buffer[128];
      if(!promptText(tr("SteamGridDB API key rejected"),key.c_str(),buffer,sizeof(buffer))||!*buffer) return;
      key=buffer; storeSet(g_global,"Wrapper/SteamGridDBKey",buffer); storeSave(g_global,LAUNCHER_INI);
      continue;
    }
    if(result!=GRIDDB_OK&&result!=GRIDDB_NOT_FOUND){ modalMessage(uiText("Cover search failed").c_str(),{tr(gridDbErrorText(result))}); return; }
    std::vector<std::string> labels={"Custom search..."};
    for(const auto &match:matches) labels.push_back(match.name);
    std::vector<const char*> names; names.reserve(labels.size());
    for(const auto &label:labels) names.push_back(label.c_str());
    int gameIndex=dropdown(row,names.data(),(int)names.size(),-1);
    if(gameIndex<0) return;
    if(gameIndex==0){
      char custom[256];
      if(!promptText(tr("Custom SteamGridDB search"),query.c_str(),custom,sizeof(custom))) continue;
      std::string nextQuery=trim(custom); if(!nextQuery.empty()) query=std::move(nextQuery);
      continue;
    }
    selectedGame=matches[gameIndex-1]; break;
  }
  std::vector<GridDbArtwork> artworks;
  std::atomic_bool artworkCancel{false}; int result=GRIDDB_NO_NET;
  runBusyTask("Loading available artwork",selectedGame.name,
              [&]{ result=griddb_fetch_artworks(key,selectedGame.id,artworks,&artworkCancel); },&artworkCancel);
  if(artworkCancel.load(std::memory_order_acquire)) return;
  if(result!=GRIDDB_OK){ modalMessage(uiText("Artwork search failed").c_str(),{tr(gridDbErrorText(result))}); return; }
  int artworkIndex=chooseCoverArtwork(artworks,selectedGame.name.c_str());
  if(artworkIndex<0) return;
  std::atomic_bool downloadCancel{false};
  runBusyTask("Downloading selected cover",selectedGame.name,[&]{
    result=griddb_download_image(artworks[artworkIndex].url,coverPath(g),&downloadCancel);
  },&downloadCancel);
  if(result!=GRIDDB_OK){
    if(!downloadCancel.load(std::memory_order_acquire)) toast(tr("Cover download failed"));
    return;
  }
  reloadCover(g);
  storeSet(g_global,artworkKey(g,"GameId").c_str(),std::to_string(selectedGame.id).c_str());
  storeSet(g_global,artworkKey(g,"BackgroundMissing").c_str(),"false");
  storeSave(g_global,LAUNCHER_INI);
  if(downloadCancel.load(std::memory_order_acquire)) return;
  std::vector<GridDbArtwork> backgrounds;
  std::atomic_bool backgroundCancel{false};
  runBusyTask("Loading background artwork",selectedGame.name,[&]{
    result=griddb_fetch_backgrounds(key,selectedGame.id,backgrounds,&backgroundCancel);
  },&backgroundCancel);
  if(backgroundCancel.load(std::memory_order_acquire)) return;
  if(result==GRIDDB_NOT_FOUND){
    storeSet(g_global,artworkKey(g,"BackgroundMissing").c_str(),"true");
    storeSave(g_global,LAUNCHER_INI);
    toast(tr("Cover downloaded. No background artwork was found."));
    return;
  }
  if(result!=GRIDDB_OK){
    modalMessage(uiText("Background search failed").c_str(),{uiText("Cover downloaded"),uiText(gridDbErrorText(result))});
    return;
  }
  const int backgroundIndex=chooseCoverArtwork(backgrounds,selectedGame.name.c_str(),true);
  if(backgroundIndex<0){ toast(tr("Cover downloaded"));return; }
  runBusyTask("Downloading selected background",selectedGame.name,[&]{
    result=griddb_download_image(backgrounds[backgroundIndex].url,backgroundPath(g),&backgroundCancel);
  },&backgroundCancel);
  if(result==GRIDDB_OK){ reloadBackground(g);toast(tr("Cover and background downloaded")); }
  else if(!backgroundCancel.load(std::memory_order_acquire))
    modalMessage(uiText("Background download failed").c_str(),{uiText("Cover downloaded"),uiText(gridDbErrorText(result))});
}

static bool runCoverImportTask(const char *title,const std::string &detail,
                               const std::function<void(const std::atomic_bool&)> &task){
  std::atomic_bool cancel{false};
  runBusyTask(title,detail,[&]{ task(cancel); },&cancel);
  return !cancel.load();
}

static void importCoverFromFile(Game &g){
  const std::string selected=browseCoverImage(parentFolder(g.path));if(selected.empty())return;
  mkdir(COVERS_DIR,0777);const std::string destination=coverPath(g),temporary=destination+".tmp";bool imported=false;std::string reason,detail;
  if(!runCoverImportTask("Importing local cover",fileNameOf(selected),[&](const std::atomic_bool &cancel){
    const auto fail=[&](const char *message,const char *technical=nullptr){reason=message;if(technical)detail=technical;remove(temporary.c_str());};struct stat info{};
    if(cancel.load())return;
    if(stat(selected.c_str(),&info)!=0||!S_ISREG(info.st_mode)){fail("The selected cover file is unavailable.",strerror(errno));return;}
    if(info.st_size<1||(uint64_t)info.st_size>32ull*1024*1024){fail("The selected cover file is too large.");return;}
    if(!recoverAtomicFile(destination)){fail("DraStic could not prepare the cover file safely.",strerror(errno));return;}
    using Surface=std::unique_ptr<SDL_Surface,decltype(&SDL_FreeSurface)>;Surface source{IMG_Load(selected.c_str()),SDL_FreeSurface};
    if(!source){fail("The selected file is not a supported image.",IMG_GetError());return;}
    if(source->w<=0||source->h<=0||source->w>8192||source->h>8192||(uint64_t)source->w*(uint64_t)source->h>16ull*1024*1024){fail("The selected image dimensions are too large.");return;}
    if(cancel.load())return;
    Surface converted{SDL_ConvertSurfaceFormat(source.get(),SDL_PIXELFORMAT_RGBA32,0),SDL_FreeSurface};source.reset();
    if(!converted||IMG_SavePNG(converted.get(),temporary.c_str())!=0){fail("DraStic could not convert the selected image to PNG.",IMG_GetError());return;}
    converted.reset();if(cancel.load()){remove(temporary.c_str());return;}Surface verify{IMG_Load(temporary.c_str()),SDL_FreeSurface};
    if(!verify||verify->w<=0||verify->h<=0){fail("DraStic could not verify the converted cover.",IMG_GetError());return;}verify.reset();
    FILE *saved=fopen(temporary.c_str(),"rb+");if(!saved){fail("DraStic could not save the converted cover.",strerror(errno));return;}
    const bool synced=fsync(fileno(saved))==0,closed=fclose(saved)==0;if(!synced||!closed){fail("DraStic could not save the converted cover.",strerror(errno));return;}
    if(cancel.load()){remove(temporary.c_str());return;}if(!replaceAtomic(destination,temporary)){fail("DraStic could not replace the current cover safely.",strerror(errno));return;}imported=true;
  }))return;
  if(imported){reloadCover(g);toast(LauncherLocalization::Translate("Cover imported").data());return;}
  std::vector<std::string> lines{std::string(LauncherLocalization::Translate(reason.empty()?"The selected cover could not be imported safely.":reason))};if(!detail.empty())lines.push_back(detail);
  modalMessage(LauncherLocalization::Translate("Cover import failed").data(),lines);
}

static void coverSettings(Game &g){
  int selection=0;
  const SDL_FRect content=contentPanel(artworkPanel());
  const SDL_FRect cards[2]={{content.x,content.y,content.w,206},{content.x,content.y+224,content.w,206}};
  static const char *titles[2]={"Download from SteamGridDB","Import cover from file"};
  static const char *kinds[2]={"Online artwork","Local image"};
  static const char *descriptions[2]={"Choose a game cover, then select optional background artwork for the Classic theme.","Choose a PNG, JPEG, WebP or BMP image from SD, USB or SMB storage. It is validated and saved safely as PNG."};
  const auto removeCustom=[&]{
    const std::string path=existingCoverPath(g);
    if(!regularFileExists(path)||!confirmBoxStatic("Remove custom cover?",{"The downloaded or imported cover will be deleted.",
        "The launcher will use the game's embedded artwork when available."},"Remove"))return;
    if(remove(path.c_str())!=0&&errno!=ENOENT)modalMessage(tr("Cover removal failed"),{strerror(errno)});
    else{if(path!=coverPath(g))remove(coverPath(g).c_str());fsdevCommitDevice("sdmc");reloadCover(g);toastStatic("Custom cover removed");}
  };
  bool hasCustom=regularFileExists(existingCoverPath(g));
  const PageScope page([&]{
    drawPageFrame(uiText("Cover settings"),g.title);
    drawGamePreview(g,artworkPanel());
    for(int index=0;index<2;index++){
      const SDL_FRect &card=cards[index];const bool current=index==selection;
      ui::Panel(card,current);
      ui::Symbol(index?ui::Icon::Folder:ui::Icon::Download,card.x+42,card.y+42,44,index?ui::ORANGE:ui::BLUE);
      const float x=card.x+84,width=card.w-84-24;
      ui::Line({x,card.y+20,width,24},tr(kinds[index]),17,ui::SOFT);
      ui::Line({x,card.y+44,width,36},tr(titles[index]),23,ui::INK,-1,current,true);
      ui::Wrapped(x,card.y+92,width,tr(descriptions[index]),18,4,ui::SOFT);
    }
  });
  beginScreenFx();
  for(;;){
    if(!beginUiFrame())return;
    SDL_Event event;navRepeat();
    while(pollUiEvent(event)){
      pumpStick(event);int tx=0,ty=0;TouchKind touch=touchFeed(event,&tx,&ty);bool choose=false;
      if(touch==TOUCH_TAP){
        if(ty<ui::TOP-8)return;
        for(int index=0;index<2;index++)if(ui::Contains(cards[index],(float)tx,(float)ty)){selection=index;choose=true;}
      }
      if(event.type==SDL_CONTROLLERBUTTONDOWN){
        if(event.cbutton.button==SDL_CONTROLLER_BUTTON_DPAD_LEFT||event.cbutton.button==SDL_CONTROLLER_BUTTON_DPAD_UP)selection=0;
        else if(event.cbutton.button==SDL_CONTROLLER_BUTTON_DPAD_RIGHT||event.cbutton.button==SDL_CONTROLLER_BUTTON_DPAD_DOWN)selection=1;
        else if(event.cbutton.button==BTN_CONFIRM)choose=true;
        else if(event.cbutton.button==BTN_Y&&hasCustom){removeCustom();hasCustom=regularFileExists(existingCoverPath(g));}
        else if(event.cbutton.button==BTN_CANCEL)return;
      }
      if(choose){if(selection==0)downloadCover(g,cards[0]);else importCoverFromFile(g);hasCustom=regularFileExists(existingCoverPath(g));}
    }
    g_page();
    if(hasCustom)drawFooterHints({{"A","Choose"},{"Y","Remove custom cover"},{"B","Back"}});
    else drawFooterHints({{"A","Choose"},{"B","Back"}});
    drawFadeIn();
    presentUi();
    waitForNextUiFrame();
  }
}

static void downloadAllCovers() {
  std::string key=storeGet(g_global,"Wrapper/SteamGridDBKey","");
  if(key.empty()){
    char buffer[128];
    if(promptText(tr("Enter your free SteamGridDB API key"),"",buffer,sizeof(buffer))){ key=buffer; storeSet(g_global,"Wrapper/SteamGridDBKey",buffer); storeSave(g_global,LAUNCHER_INI); }
    else { toast(tr("A SteamGridDB API key is required")); return; }
  }
  mkdir(COVERS_DIR,0777);
  struct CoverJob { std::string gameKey,title,cover,background; long id=0; };
  struct ArtworkResult { std::string gameKey; long id=0; bool cover=false,background=false,backgroundMissing=false; };
  std::vector<CoverJob> pending;
  for(const Game &game:g_games){
    const bool cover=!regularFileExists(existingCoverPath(game));
    const bool background=!regularFileExists(backgroundPath(game))&&
        strcmp(storeGet(g_global,artworkKey(game,"BackgroundMissing").c_str(),"false"),"true");
    if(cover||background)
      pending.push_back({game.key,game.title,cover?coverPath(game):std::string{},background?backgroundPath(game):std::string{},
                        strtol(storeGet(g_global,artworkKey(game,"GameId").c_str(),"0"),nullptr,10)});
  }
  if(pending.empty()){ toast(tr("All artwork already downloaded")); return; }
  std::atomic_bool cancel{false};
  std::atomic_int ok{0},fail{0};
  std::vector<ArtworkResult> downloaded;
  char queued[96];snprintf(queued,sizeof(queued),tr("%d games queued"),(int)pending.size());
  runBusyTask("Downloading artwork",queued,[&]{
    for(const auto &job:pending){
      if(cancel.load(std::memory_order_acquire)) break;
      ArtworkResult saved;saved.gameKey=job.gameKey;saved.id=job.id;
      int result=GRIDDB_OK;
      if(saved.id<=0){
        std::vector<GridDbGameResult> matches;
        result=griddb_search_games(key,job.title,matches,&cancel);
        if(result==GRIDDB_OK) saved.id=matches.front().id;
      }
      if(result!=GRIDDB_OK){
        if(result!=GRIDDB_CANCELLED) fail.fetch_add(1,std::memory_order_relaxed);
        continue;
      }
      bool failed=false;
      if(!job.cover.empty()){
        std::vector<GridDbArtwork> artworks;
        result=griddb_fetch_artworks(key,saved.id,artworks,&cancel);
        if(result==GRIDDB_OK) result=griddb_download_image(artworks.front().url,job.cover,&cancel);
        saved.cover=result==GRIDDB_OK;
        failed=result!=GRIDDB_OK&&result!=GRIDDB_CANCELLED;
      }
      if(!job.background.empty()&&!cancel.load(std::memory_order_acquire)){
        result=griddb_fetch_background(key,saved.id,job.background,&cancel);
        saved.background=result==GRIDDB_OK;saved.backgroundMissing=result==GRIDDB_NOT_FOUND;
        failed|=result!=GRIDDB_OK&&result!=GRIDDB_NOT_FOUND&&result!=GRIDDB_CANCELLED;
      }
      if(saved.cover||saved.background) ok.fetch_add(1,std::memory_order_relaxed);
      if(failed) fail.fetch_add(1,std::memory_order_relaxed);
      downloaded.emplace_back(std::move(saved));
    }
  },&cancel);
  for(const auto &saved:downloaded) if(Game *game=findGameByKey(saved.gameKey)){
    storeSet(g_global,artworkKey(*game,"GameId").c_str(),std::to_string(saved.id).c_str());
    if(saved.background||saved.backgroundMissing)
      storeSet(g_global,artworkKey(*game,"BackgroundMissing").c_str(),saved.backgroundMissing?"true":"false");
    if(saved.cover) reloadCover(*game);
    if(saved.background) reloadBackground(*game);
  }
  storeSave(g_global,LAUNCHER_INI);
  char message[128]; snprintf(message,sizeof(message),tr("Artwork: %d updated, %d failed%s"),ok.load(),fail.load(),cancel.load()?tr(" (cancelled)"):"");
  toast(message);
}

// A picture the way the HOME Menu will show it.
static SDL_Texture *shortcutIconTexture(const std::string &path){
  SDL_Surface *icon=forwarder_icon(path);
  SDL_Texture *texture=icon?SDL_CreateTextureFromSurface(g_ren,icon):nullptr;
  SDL_FreeSurface(icon);
  return texture;
}

// The icon in the game's file. Games in archives get the launcher's.
static std::string gameShortcutIcon(const Game &g){
  const std::string folder=std::string(DATA_DIR)+"/forwarders",path=folder+"/game-icon.png";
  std::vector<Uint8> pixels;
  if(decodeNdsBannerIcon(g.path,pixels)){
    mkdir(folder.c_str(),0777);
    SDL_Surface *icon=SDL_CreateRGBSurfaceWithFormatFrom(pixels.data(),32,32,32,32*4,SDL_PIXELFORMAT_RGBA32);
    const bool saved=icon&&IMG_SavePNG(icon,path.c_str())==0;
    SDL_FreeSurface(icon);
    if(saved) return path;
  }
  return "romfs:/forwarder-icon.jpg";
}

static bool pickIcon(Game &g, char *outPath, size_t outSize) {
  std::string base = std::string(DATA_DIR) + "/forwarders", tmp = base + "/iconpick";
  mkdir(base.c_str(),0777); mkdir(tmp.c_str(),0777);
  if(DIR*d=opendir(tmp.c_str())){ struct dirent*e; while((e=readdir(d))) if(e->d_name[0]!='.') remove((tmp+"/"+std::string(e->d_name)).c_str()); closedir(d); }
  std::vector<std::string> paths{gameShortcutIcon(g)}; struct stat st;
  { std::string cp=existingCoverPath(g); if(stat(cp.c_str(),&st)==0) paths.push_back(cp); }
  std::string key = storeGet(g_global,"Wrapper/SteamGridDBKey","");
  if(!key.empty()){
    int nf=0;
    std::atomic_bool cancel{false};
    runBusyTask("Fetching icons from SteamGridDB...",g.title,[&]{ nf=griddb_fetch_icons(key,g.title,tmp,12,&cancel); },&cancel);
    for(int i=0;i<nf;i++){ char p[300]; snprintf(p,sizeof(p),"%s/gicon_%d.png",tmp.c_str(),i); paths.push_back(p); }
  }
  // The last cell is for a picture from a file.
  const int files=(int)paths.size(),n=files+1,cols=std::min(n,g_launcherPortrait?3:5),rows=(n+cols-1)/cols;
  const SDL_FRect area{ui::Margin(),ui::TOP+8,SW-ui::Margin()*2,SH-ui::TOP-footerHeight()-30};
  const float gap=24,cell=std::floor(std::max(72.f,std::min({200.f,(area.w-(cols-1)*gap)/cols,(area.h-(rows-1)*gap)/rows})));
  const float x0=area.x+(area.w-cols*cell-(cols-1)*gap)/2,y0=area.y+std::max(0.f,(area.h-rows*cell-(rows-1)*gap)/2);
  std::vector<SDL_FRect> cells;
  for(int i=0;i<n;i++) cells.push_back({x0+i%cols*(cell+gap),y0+i/cols*(cell+gap),cell,cell});
  std::vector<SDL_Texture*> tex(n,nullptr);
  for(int i=0;i<files;i++) tex[i]=shortcutIconTexture(paths[i]);
  const auto browse=[&]{
    const std::string selected=browseCoverImage(parentFolder(g.path));
    beginScreenFx();
    if(selected.empty()) return false;
    SDL_Surface *icon=forwarder_icon(selected);
    SDL_FreeSurface(icon);
    if(!icon){ modalMessageStatic("Choose an icon",{"The selected file is not a supported image."}); return false; }
    paths.push_back(selected);
    return true;
  };
  int sel=0, chosen=-1; bool done=false; beginScreenFx();
  while(!done){
    if(!beginUiFrame()){ done=true; break; }
    SDL_Event e; navRepeat();
    while(pollUiEvent(e)){ pumpStick(e);
      int tx=0,ty=0; const TouchKind touch=touchFeed(e,&tx,&ty);
      if(touch==TOUCH_SCROLL_UP) sel=std::min(n-1,sel+cols);
      if(touch==TOUCH_SCROLL_DOWN) sel=std::max(0,sel-cols);
      if(touch==TOUCH_TAP){
        if(ty<ui::TOP-8) done=true;
        for(int i=0;i<n;i++) if(ui::Contains(cells[i],(float)tx,(float)ty)){ sel=chosen=i; done=true; }
      }
      if(e.type!=SDL_CONTROLLERBUTTONDOWN) continue;
      switch(e.cbutton.button){
        case SDL_CONTROLLER_BUTTON_DPAD_RIGHT: sel=(sel+1)%n; break;
        case SDL_CONTROLLER_BUTTON_DPAD_LEFT:  sel=(sel+n-1)%n; break;
        case SDL_CONTROLLER_BUTTON_DPAD_DOWN:  sel=ui::Nearest(cells,sel,2); break;
        case SDL_CONTROLLER_BUTTON_DPAD_UP:    sel=ui::Nearest(cells,sel,-2); break;
        case BTN_CONFIRM: chosen=sel; done=true; break;
        case BTN_CANCEL:  done=true; break;
      }
    }
    if(chosen==files&&!browse()){ chosen=-1; done=false; continue; }
    drawPageFrame(uiText("Choose an icon"), g.title);
    for(int i=0;i<n;i++){
      if(i==sel) ui::Ring(cells[i],16);
      ui::Round(cells[i],16,ui::TILE);
      if(i==files){
        ui::Symbol(ui::Icon::Folder,cells[i].x+cell/2,cells[i].y+cell*.4f,cell*.3f,ui::ORANGE);
        ui::Line({cells[i].x+8,cells[i].y+cell*.66f,cell-16,26},tr("Local image"),18,ui::INK,0);
      } else if(tex[i]) ui::Picture(tex[i],cells[i],16,true);
      else ui::Line(cells[i],"?",32,ui::SOFT,0);
    }
    drawFooterHints({{"A",sel==files?"Open":"Use icon"},{"B","Back"}});
    drawFadeIn(); presentUi(); waitForNextUiFrame();
  }
  for(auto t:tex) if(t) SDL_DestroyTexture(t);
  if(chosen>=0){ snprintf(outPath,outSize,"%s",paths[chosen].c_str()); return true; }
  return false;
}

static void forwarderWizard(Game &g) {
  char name[256]; snprintf(name,sizeof(name),"%s",g.title.c_str());
  char author[128]; snprintf(author,sizeof(author),"%s","naga");
  char icon[300]={0};
  { struct stat st; std::string cp=existingCoverPath(g);
    snprintf(icon,sizeof(icon),"%s",(stat(cp.c_str(),&st)==0?cp:gameShortcutIcon(g)).c_str()); }
  const SDL_FRect iconPanel=artworkPanel(300),content=contentPanel(iconPanel);
  const std::vector<SDL_FRect> rects={iconPanel,{content.x,content.y,content.w,92},{content.x,content.y+104,content.w,92},
                                      {content.x,content.y+216,content.w,84}};
  const int isz=260;
  SDL_Texture *iconTex=shortcutIconTexture(icon);
  int sel=3; bool done=false; beginScreenFx();
  const PageScope page([&]{
    drawPageFrame(uiText("Create HOME shortcut"), g.title);
    ui::Panel(rects[0],sel==0);
    const SDL_FRect picture{iconPanel.x+(iconPanel.w-isz)/2,iconPanel.y+20,(float)isz,(float)isz};
    if(iconTex) ui::Picture(iconTex,picture,14,true);
    else { ui::Round(picture,14,ui::FAINT); ui::Line(picture,tr("Icon"),22,ui::SOFT,0); }
    const auto field=[&](int index,const char *label,const char *value){
      const SDL_FRect &rect=rects[index];
      ui::Panel(rect,sel==index);
      ui::Line({rect.x+28,rect.y+14,rect.w-90,24},tr(label),17,ui::SOFT);
      ui::Line({rect.x+28,rect.y+40,rect.w-90,36},value,23,ui::INK,-1,sel==index,true);
      ui::Symbol(ui::Icon::Edit,rect.x+rect.w-36,rect.y+rect.h/2,28,ui::SOFT);
    };
    field(1,"Name",name);
    field(2,"Author",author);
    ui::Button(rects[3],tr("Create shortcut"),sel==3,ui::INK,ui::Icon::Home);
  });

  auto edit=[&](const char *header,char *buffer,size_t size){
    char value[256];
    if(promptText(header,buffer,value,sizeof(value))&&value[0]&&size){ size_t length=std::min(strlen(value),size-1); memcpy(buffer,value,length); buffer[length]=0; }
  };
  auto build=[&](){
    drawStatus(tr("Creating HOME shortcut"),g.title,-1,tr("Building + installing forwarder..."));
    presentUi();
    appletSetCpuBoostMode(ApmCpuBoostMode_FastLoad);
    const std::string &shortcutKey=g.key;
    std::vector<std::string> legacyKeys;
    const auto appendLegacy=[&](const std::string &key){if(!key.empty()&&key!=shortcutKey&&std::find(legacyKeys.begin(),legacyKeys.end(),key)==legacyKeys.end())legacyKeys.push_back(key);};
    appendLegacy(g.pathKey);if(g.legacyUnique)appendLegacy(g.legacyKey);
    // A short-lived 1.0.8 test build used the content fingerprint as identity.
    appendLegacy(stableGameKey(g.gameCode,g.fingerprint));
    char err[256]={0}; bool ok=forwarder_create(shortcutKey,name,author,icon,legacyKeys,err,sizeof(err));
    appletSetCpuBoostMode(ApmCpuBoostMode_Normal);
    if(ok){ toastStatic("HOME shortcut installed"); done=true; }
    else modalMessage(tr("Shortcut failed"), { err[0]?err:tr("Unknown error") });
    beginScreenFx();
  };
  auto activate=[&](){
    if(sel==0){ char p[300]; if(pickIcon(g,p,sizeof(p))){ snprintf(icon,sizeof(icon),"%s",p); if(iconTex)SDL_DestroyTexture(iconTex); iconTex=shortcutIconTexture(icon); sel=3; } }
    else if(sel==1) edit(tr("Shortcut name"), name, sizeof(name));
    else if(sel==2) edit(tr("Author"), author, sizeof(author));
    else build();
  };

  while(!done){
    if(!beginUiFrame()){ done=true; break; }
    SDL_Event e; navRepeat();
    while(!done&&pollUiEvent(e)){
      pumpStick(e);
      int tx=0,ty=0;
      if(touchFeed(e,&tx,&ty)==TOUCH_TAP){
        if(ty<ui::TOP-8) done=true;
        for(int index=0;index<(int)rects.size();index++)
          if(ui::Contains(rects[index],(float)tx,(float)ty)){ sel=index; activate(); break; }
        continue;
      }
      if(e.type!=SDL_CONTROLLERBUTTONDOWN) continue;
      switch(e.cbutton.button){
        case SDL_CONTROLLER_BUTTON_DPAD_LEFT:  sel=ui::Nearest(rects,sel,-1); break;
        case SDL_CONTROLLER_BUTTON_DPAD_RIGHT: sel=ui::Nearest(rects,sel,1); break;
        case SDL_CONTROLLER_BUTTON_DPAD_UP:    sel=ui::Nearest(rects,sel,-2); break;
        case SDL_CONTROLLER_BUTTON_DPAD_DOWN:  sel=ui::Nearest(rects,sel,2); break;
        case BTN_CONFIRM: activate(); break;
        case BTN_CANCEL:  done=true; break;
      }
    }
    g_page();
    drawFooterHints({{"A",sel==3?"Create":"Change"},{"B","Back"}});
    drawFadeIn(); presentUi(); waitForNextUiFrame();
  }
  if(iconTex) SDL_DestroyTexture(iconTex);
}


// Draws a large card with a game's background, or else its cover out of focus. Returns the picture's box.
static SDL_FRect drawGameCard(Game &game,const SDL_FRect &rect,const std::string &action,bool selected){
  g_cover_budget=std::max(g_cover_budget,2);
  ensureCover(game,true);
  queueCoverDecode(game,true,true);
  if(game.background) game.backgroundUse=++g_coverUseSerial;
  for(SDL_Texture *texture:{game.cover,game.background}) if(texture){
    SDL_SetTextureAlphaMod(texture,255); SDL_SetTextureColorMod(texture,255,255,255);
  }
  ui::Card card;
  card.background=game.background;
  card.caption="Nintendo DS";
  card.title=game.title;
  card.detail=game.gameCode;
  card.action=action;
  if(!game.cover) card.missing=tr("NO COVER");
  if(!game.coverIsRomIcon) card.cover=game.cover;
  const SDL_FRect picture=ui::DrawCard(rect,card,selected);
  if(game.cover&&game.coverIsRomIcon){
    if(!game.background) ui::Blurred(game.cover,picture,22,false);
    const float room=picture.h-40;
    drawIcon(game,picture.x+picture.w-20-room/2,picture.y+picture.h/2,room);
  }
  return picture;
}
static void drawGameBadges(const Game &game,const SDL_FRect &picture,bool large);

// The large card, the tiles beside it or below it, and the buttons at the end. The last one, Delete, is on the right.
enum GameMenuItem { MENU_LAUNCH, MENU_SETTINGS, MENU_FAVORITE, MENU_COVER, MENU_SHORTCUT, MENU_RENAME, MENU_CLEAR, MENU_DELETE, MENU_COUNT };
static std::vector<ui::Tile> gameMenuItems(const Game &game){
  const bool favorite=g_favorites.count(game.key)!=0;
  return {{ui::Icon::Play,ui::INK,tr("Launch"),""},
          {ui::Icon::Settings,ui::BLUE,tr("Game settings"),tr(game.hasCfg?"This game":"Global settings")},
          {ui::Icon::Star,ui::ORANGE,tr("Favorite"),tr(favorite?"On":"Off"),favorite},
          {ui::Icon::Image,ui::VIOLET,tr("Cover settings"),""},
          {ui::Icon::Home,ui::GREEN,tr("Create HOME shortcut"),""},
          {ui::Icon::Edit,ui::INK,tr("Rename game"),""},
          {ui::Icon::Reset,ui::INK,tr("Clear game settings"),""},
          {ui::Icon::Delete,ui::RED,tr("Delete game"),""}};
}
static std::vector<SDL_FRect> gameMenuRects(const std::vector<ui::Tile> &items){
  constexpr float gap=18;
  const float left=ui::Margin(),right=SW-ui::Margin();
  const SDL_FRect card{left,ui::TOP,g_launcherPortrait?right-left:580,g_launcherPortrait?480.f:452.f};
  const float x0=g_launcherPortrait?left:card.x+card.w+gap,y0=g_launcherPortrait?card.y+card.h+gap:card.y;
  const float tileWidth=(right-x0-gap)/2,tileHeight=g_launcherPortrait?170:(card.h-gap)/2;
  std::vector<SDL_FRect> rects{card};
  for(int index=0;index<4;index++)
    rects.push_back({x0+index%2*(tileWidth+gap),y0+index/2*(tileHeight+gap),tileWidth,tileHeight});
  float x=left,y=y0+tileHeight*2+gap+20;
  for(size_t index=rects.size();index<items.size();index++){
    const float width=std::min(ui::PillWidth(items[index].label),right-left);
    if(x>left&&x+width>right){ x=left; y+=72; }
    rects.push_back({index+1==items.size()?right-width:x,y,width,60});
    x+=width+12;
  }
  return rects;
}
static void drawGameMenu(Game &game,int selection){
  const auto items=gameMenuItems(game);
  const auto rects=gameMenuRects(items);
  drawPageFrame(game.title,uiText("Game menu"));
  drawGameBadges(game,drawGameCard(game,rects[0],tr("Launch"),selection==0),true);
  for(int index=1;index<(int)items.size();index++){
    if(index<=MENU_SHORTCUT) ui::DrawTile(rects[index],items[index],selection==index);
    else ui::DrawPill(rects[index],items[index],selection==index);
  }
}
static int perGameMenu(Game &g, SDL_GameController *pad) {
  int sel=0;
  std::string gp = std::string(GAMECFG_DIR) + "/" + g.key + ".ini";
  std::string pathGp = std::string(GAMECFG_DIR) + "/" + g.pathKey + ".ini";
  std::string legacyGp = std::string(GAMECFG_DIR) + "/" + g.legacyKey + ".ini";
  if(regularFileExists(gp)) storeLoad(g_game,gp.c_str());
  else if(!g.pathKey.empty()&&regularFileExists(pathGp)) storeLoad(g_game,pathGp.c_str());
  else if(g.legacyUnique&&!g.legacyKey.empty()&&regularFileExists(legacyGp)) storeLoad(g_game,legacyGp.c_str());
  else g_game.kv.clear();
  normalizeCpuThreads(g_game);
  retireDSLogoBackground(g_game);
  migrateStylusMode(g_game,false);
  migrateLowLatency(g_game,storeGet(g_global,"Wrapper/Renderer","deko3d"),false);
  migrateHires3D(g_game);
  storeRemove(g_game,"Wrapper/CpuBoost");
  const PageScope page([&]{ drawGameMenu(g,sel); });
  beginScreenFx();
  for(;;){
    if(!beginUiFrame()) return 0;
    SDL_Event e;
    navRepeat();
    while(pollUiEvent(e)){
      pumpStick(e);
      const auto rects=gameMenuRects(gameMenuItems(g));
      int tx=0,ty=0;
      if(touchFeed(e,&tx,&ty)==TOUCH_TAP){
        if(ty<ui::TOP-8) return 0;
        for(int i=0;i<MENU_COUNT;i++) if(ui::Contains(rects[i],(float)tx,(float)ty)){
          sel=i;
          SDL_Event a; memset(&a,0,sizeof(a)); a.type=SDL_CONTROLLERBUTTONDOWN; a.cbutton.button=BTN_CONFIRM; SDL_PushEvent(&a);
          break;
        }
        continue;
      }
      if(e.type!=SDL_CONTROLLERBUTTONDOWN) continue;
      switch(e.cbutton.button){
        case SDL_CONTROLLER_BUTTON_DPAD_UP: sel=ui::Nearest(rects,sel,-2); break;
        case SDL_CONTROLLER_BUTTON_DPAD_DOWN: sel=ui::Nearest(rects,sel,2); break;
        case SDL_CONTROLLER_BUTTON_DPAD_LEFT: sel=ui::Nearest(rects,sel,-1); break;
        case SDL_CONTROLLER_BUTTON_DPAD_RIGHT: sel=ui::Nearest(rects,sel,1); break;
        case BTN_CANCEL: return 0;
        case BTN_CONFIRM:
          if(sel==MENU_LAUNCH) return 1;
          else if(sel==MENU_SETTINGS){
            g_active=&g_game;
            runSettingsRoot(pad,g.title.c_str());
            g_active=&g_global;
            mkdir(GAMECFG_DIR,0777);
            bool saved=true;
            if(g_game.kv.empty()){
              if(remove(gp.c_str())!=0&&errno!=ENOENT) saved=false;
            } else saved=storeSave(g_game,gp.c_str());
            if(saved&&g.legacyUnique&&legacyGp!=gp) remove(legacyGp.c_str());
            if(saved&&pathGp!=gp) remove(pathGp.c_str());
            g.hasCfg=saved&&!g_game.kv.empty();
            if(!saved) modalMessageStatic("Game settings",{"Could not save the per-game settings."});
          }
          else if(sel==MENU_RENAME){
            char buf[128];
            if(promptText(tr("Rename game"), g.title.c_str(), buf, sizeof(buf))){
              g.title = buf;
              storeSet(g_titles, g.key.c_str(), buf);
              if(g.legacyUnique&&!g.legacyKey.empty()) storeRemove(g_titles,g.legacyKey.c_str());
              storeSave(g_titles, TITLES_INI);
            }
          }
          else if(sel==MENU_COVER) coverSettings(g);
          else if(sel==MENU_FAVORITE){
            if(!g_favorites.erase(g.key)) g_favorites.insert(g.key);
            saveLibraryOrganization(); rebuildLibraryView();
          }
          else if(sel==MENU_SHORTCUT) forwarderWizard(g);
          else if(sel==MENU_CLEAR&&confirmBoxStatic("Clear game settings?",{"This game's settings return to the global settings."},"Clear")){
            g_game.kv.clear(); remove(gp.c_str());
            if(g.legacyUnique&&!g.legacyKey.empty()) remove(legacyGp.c_str());
            g.hasCfg=false; toastStatic("Game settings cleared");
          }
          else if(sel==MENU_DELETE){
            if(confirmBox(tr("Delete game?"),{g.title,"",tr("This permanently deletes the game file from its storage device. This cannot be undone.")},"Delete")){
              if(remove(g.path.c_str())!=0){
                modalMessage(tr("Delete failed"),{strerror(errno)});
                break;
              }
              remove(coverPath(g).c_str());
              remove(backgroundPath(g).c_str());
              storeRemovePrefix(g_global,("Artwork/"+g.key+"/").c_str());
              g_favorites.erase(g.key);saveLibraryOrganization();
              remove(gp.c_str());
              if(!g.pathKey.empty()){
                remove((std::string(COVERS_DIR)+"/"+g.pathKey+".png").c_str());
                remove(pathGp.c_str());storeRemove(g_titles,g.pathKey.c_str());storeRemove(g_recent,g.pathKey.c_str());
              }
              if(g.legacyUnique&&!g.legacyKey.empty()){
                remove((std::string(COVERS_DIR)+"/"+g.legacyKey+".png").c_str());
                remove(legacyGp.c_str());
                storeRemove(g_titles,g.legacyKey.c_str());
                storeRemove(g_recent,g.legacyKey.c_str());
              }
              storeRemove(g_titles,g.key.c_str()); storeSave(g_titles,TITLES_INI);
              storeRemove(g_recent,g.key.c_str()); storeSave(g_recent,RECENT_INI);
              toastStatic("Game deleted");
              return 2;
            }
          }
          break;
      }
    }
    g_page();
    drawFooterHints({{"A",sel==MENU_LAUNCH?"Launch":"Select"},{"B","Back"}});
    drawFadeIn(); presentUi(); waitForNextUiFrame();
  }
}

// ---------------------------------------------------------------------------
// First-launch setup progress
// ---------------------------------------------------------------------------
// The bundled core, emulator NRO and resources are copied out of romfs on the
// first launch after an update. The copy stays on the UI thread and repaints
// between chunks; nothing is drawn until a byte is actually written, so an
// up-to-date install still launches instantly.
static long long   g_setupTotal=0,g_setupDone=0;
static int         g_setupPct=-1;
static bool        g_setupAborted=false;
static std::string g_setupDetail;

static void drawSetupProgress(int pct,const char *msg,const char *detail) {
  drawStatus(msg?msg:"",detail?detail:"",pct/100.0,std::to_string(pct)+"%");
  drawLauncherMark();
  presentUi();
}

// Repaints only when the whole-percent figure moves.
static void setupTick(long long bytes) {
  g_setupDone+=bytes;
  if(g_setupTotal<=0||g_setupAborted) return;
  const long long done=std::min(g_setupDone,g_setupTotal);
  const int pct=(int)(done*100/g_setupTotal);
  if(pct==g_setupPct) return;
  g_setupPct=pct;
  if(!beginUiFrame()){ g_setupAborted=true; return; }
  SDL_Event event; while(pollUiEvent(event)) pumpStick(event);
  drawSetupProgress(pct,LauncherLocalization::Translate("Preparing emulator files").data(),
                    g_setupDetail.c_str());
}

static long long setupFileBytes(const char *path) {
  struct stat st{};
  return stat(path,&st)==0&&S_ISREG(st.st_mode)?(long long)st.st_size:0;
}

static bool extractFromRomfs(const char *src, const char *dst, bool force=false) {
  struct stat ss{},ds{};
  if(stat(src,&ss)!=0||!S_ISREG(ss.st_mode)||!recoverAtomicFile(dst)) return false;
  if (!force && stat(dst,&ds)==0 && ds.st_size==ss.st_size) return true;
  std::string tmp = std::string(dst) + ".tmp";
  FILE *in=fopen(src,"rb"), *out=fopen(tmp.c_str(),"wb");
  if(!in||!out){ if(in)fclose(in); if(out)fclose(out); return false; }
  static char buf[1<<16]; size_t n; bool ok=true;
  while((n=fread(buf,1,sizeof(buf),in))>0){
    if(fwrite(buf,1,n,out)!=n){ ok=false; break; }
    setupTick((long long)n);
    if(g_setupAborted){ ok=false; break; }
  }
  if(ferror(in)) ok=false;
  if(fflush(out)!=0||fsync(fileno(out))!=0) ok=false;
  if(fclose(in)!=0) ok=false;
  if(fclose(out)!=0) ok=false;
  if(!ok){ remove(tmp.c_str()); return false; }
  struct stat temporary{};
  if(stat(tmp.c_str(),&temporary)!=0||temporary.st_size!=ss.st_size||!replaceAtomic(dst,tmp)){
    remove(tmp.c_str());
    return false;
  }
  return stat(dst,&ds)==0 && ds.st_size==ss.st_size;
}

static bool extractTree(const std::string &src, const std::string &dst, bool force) {
  mkdir(dst.c_str(), 0777);
  DIR *d = opendir(src.c_str());
  if (!d) return false;
  bool ok = true;
  struct dirent *e;
  while ((e = readdir(d))) {
    if (e->d_name[0] == '.') continue;
    std::string s = src + "/" + e->d_name, t = dst + "/" + e->d_name;
    struct stat st;
    if (stat(s.c_str(), &st) == 0 && S_ISDIR(st.st_mode))
      ok = extractTree(s, t, force) && ok;
    else
      ok = extractFromRomfs(s.c_str(), t.c_str(), force) && ok;
  }
  closedir(d);
  return ok;
}

static const char *BUILD_STAMP = __DATE__ " " __TIME__;
static const char *RES_MARKER = "sdmc:/switch/drastic/system/.drastic_build";
static const char *BUNDLED_SHADER_MARKER =
    "sdmc:/switch/drastic/shaders/Bundled/.drasticds_nx_build";

static bool bundledShadersPresent() {
  static const char *manifests[] = {
    "lcd1x+natural_vision.dfx",
    "lcd1x+nds_color+natural_vision.dfx",
    "lcd1x+nds_color.dfx",
    "lcd1x.dfx",
    "natural_vision.dfx",
    "nds_color.dfx",
    "sharp_bilinear+natural_vision.dfx",
    "sharp_bilinear+nds_color+natural_vision.dfx",
    "sharp_bilinear+nds_color.dfx",
    "sharp_bilinear.dfx",
    "zfast_lcd+dsi_color.dfx",
    "zfast_lcd+dslite_color+natural_vision.dfx",
    "zfast_lcd+dslite_color.dfx",
    "zfast_lcd+natural_vision.dfx",
    "zfast_lcd+nds_color+natural_vision.dfx",
    "zfast_lcd+nds_color.dfx",
    "zfast_lcd.dfx",
    "xbr-sabr/4XBR_v1.1_Low configuration.dfx",
    "xbr-sabr/SABR_v3.0.dfx",
  };
  const std::string root=BUNDLED_SHADERS_DIR;
  if(!regularFileExists(root+"/README.md")||
     !regularFileExists(root+"/NOTICE.md")||
     !regularFileExists(root+"/COPYING")) return false;
  for(const char *manifest:manifests){
    const std::string dfx=root+"/"+manifest;
    std::string dsd=dfx.substr(0,dfx.size()-4)+".dsd";
    const std::string pack=dfx+".nxvk";
    if(!regularFileExists(dfx)||!regularFileExists(dsd)||
       !regularFileExists(pack+"/pack.info")||
       !regularFileExists(pack+"/pass0.vert.spv")||
       !regularFileExists(pack+"/pass0.frag.spv")) return false;
    const std::string native=dfx+".nxdk";
    if(!regularFileExists(native+"/pack.info")||
       !regularFileExists(native+"/pass0.vert.dksh")||
       !regularFileExists(native+"/pass0.frag.dksh")) return false;
  }
  return true;
}

static bool ensureBundledShaders() {
  char current[64]={0};
  FILE *file=fopen(BUNDLED_SHADER_MARKER,"r");
  if(file){
    if(!fgets(current,sizeof(current),file)) current[0]=0;
    fclose(file);
  }
  const std::string marker=std::string("1 ")+BUILD_STAMP;
  if(trim(current)==marker&&bundledShadersPresent()) return true;
  toast(tr("Installing bundled custom shaders (one-time)..."));
  const bool ok=extractTree("romfs:/shaders",BUNDLED_SHADERS_DIR,true)&&
                bundledShadersPresent();
  if(ok) writeAtomicText(BUNDLED_SHADER_MARKER,marker+"\n");
  return ok;
}

static bool ensureResources() {
  char cur[64] = {0};
  FILE *f = fopen(RES_MARKER, "r");
  if (f) { if (!fgets(cur, sizeof(cur), f)) cur[0] = 0; fclose(f); }
  const bool present = bundledResourcesPresent();
  const std::string marker=std::string("109-pokemon-save-v1-cheats-compatible-merged-v3 ")+BUILD_STAMP;
  if(trim(cur)==marker&&present) return true;
  mkdir(SYSTEM_DIR, 0777);
  const std::string system=SYSTEM_DIR;
  bool ok=extractFromRomfs("romfs:/res/game_database.xml",
                           (system+"/game_database.xml").c_str(),true);
  const std::string cheatDatabase=system+"/usrcheat.dat";
  if(!regularFileExists(cheatDatabase)||
     supersededBundledCheatDatabase(cheatDatabase))
    ok=extractFromRomfs("romfs:/res/usrcheat.dat",
                        cheatDatabase.c_str(),true)&&ok;
  ok=bundledResourcesPresent()&&ok;
  if(ok) writeAtomicText(RES_MARKER,marker+"\n");
  return ok;
}

static bool ensureBundledFile(const char *src,const char *dst,const std::string &marker) {
  char cur[48] = {0};
  FILE *f = fopen(marker.c_str(), "r");
  if (f) { if (!fgets(cur, sizeof(cur), f)) cur[0] = 0; fclose(f); }
  struct stat st;
  if(trim(cur)==BUILD_STAMP&&stat(dst,&st)==0&&S_ISREG(st.st_mode)) return true;
  if(!extractFromRomfs(src,dst,true)) return false;
  writeAtomicText(marker,std::string(BUILD_STAMP)+"\n");
  return true;
}

static bool ensureCore(const char *src,const char *dst,const std::string &build) {
  return ensureBundledFile(src,dst,std::string(CORES_DIR)+"/.core_build_"+build);
}

static bool sameNroBuild(const char *first,const char *second) {
  struct stat firstStat{},secondStat{};
  if(stat(first,&firstStat)!=0||stat(second,&secondStat)!=0||
     !S_ISREG(firstStat.st_mode)||!S_ISREG(secondStat.st_mode)||
     firstStat.st_size!=secondStat.st_size) return false;
  auto readIdentity=[](const char *path,u8 identity[32]){
    u8 header[0x50];
    FILE *file=fopen(path,"rb");
    if(!file) return false;
    bool ok=fseek(file,0x10,SEEK_SET)==0&&fread(header,1,sizeof(header),file)==sizeof(header);
    if(fclose(file)!=0) ok=false;
    if(!ok||memcmp(header,"NRO0",4)!=0) return false;
    memcpy(identity,header+0x30,32);
    return std::any_of(identity,identity+32,[](u8 byte){ return byte!=0; });
  };
  u8 firstId[32],secondId[32];
  return readIdentity(first,firstId)&&readIdentity(second,secondId)&&
         memcmp(firstId,secondId,sizeof(firstId))==0;
}

static bool ensureEmu(const char *src,const char *dst) {
  if(sameNroBuild(src,dst)) return true;
  return extractFromRomfs(src,dst,true)&&sameNroBuild(src,dst);
}

static std::string libraryTabLabel(int tab){
  static const char *labels[]={"Recent","All games","Favorites"};
  return tab>=0&&tab<libraryTabCount()?uiText(labels[tab]):std::string{};
}

struct LibraryHeaderLayout {
  SDL_FRect bar;
  std::array<SDL_FRect,3> tabs;
  SDL_FRect settings;
};

static LibraryHeaderLayout libraryHeaderLayout(){
  LibraryHeaderLayout layout{};
  float x=ui::Margin()+5;
  for(int tab=0;tab<libraryTabCount();tab++){
    const float width=60+(ui::TextWidth(libraryTabLabel(tab),19)+16)*g_libraryTabOpen[tab];
    layout.tabs[tab]={x,ui::HEADER_TOP+5,width,ui::HEADER_HEIGHT-10};
    x+=width;
  }
  layout.bar={ui::Margin(),ui::HEADER_TOP,x+5-ui::Margin(),ui::HEADER_HEIGHT};
  layout.settings={SW-ui::Margin()-ui::HEADER_HEIGHT,ui::HEADER_TOP,ui::HEADER_HEIGHT,ui::HEADER_HEIGHT};
  return layout;
}

// A tab, the settings (after the tabs), or -1.
static int libraryHeaderHit(int x,int y){
  const LibraryHeaderLayout layout=libraryHeaderLayout();
  if(ui::Contains(layout.settings,(float)x,(float)y)) return libraryTabCount();
  for(size_t index=0;index<layout.tabs.size();index++)
    if(ui::Contains(layout.tabs[index],(float)x,(float)y)) return (int)index;
  return -1;
}

static void drawLibraryHeader(){
  const Uint32 now=SDL_GetTicks();
  const float dt=std::min(0.05f,(now-g_libraryAnimationTick)/1000.0f);
  g_libraryAnimationTick=now;
  for(int tab=0;tab<libraryTabCount();tab++){
    const float target=tab==libraryTabIndex()?1.0f:0.0f;
    if(!g_uiAnimations) g_libraryTabOpen[tab]=target;
    else g_libraryTabOpen[tab]+=(target-g_libraryTabOpen[tab])*(1-std::exp(-18*dt));
    if(std::fabs(target-g_libraryTabOpen[tab])<0.004f) g_libraryTabOpen[tab]=target;
    else g_interactionAnimationUntil=now+100;
  }
  const LibraryHeaderLayout layout=libraryHeaderLayout();
  ui::Round(layout.bar,ui::HEADER_HEIGHT/2,ui::TILE);
  static const ui::Icon icons[]={ui::Icon::Clock,ui::Icon::Grid,ui::Icon::Star};
  for(int tab=0;tab<libraryTabCount();tab++){
    const SDL_FRect &rect=layout.tabs[tab];
    const bool selected=tab==libraryTabIndex();
    if(selected) ui::Round(rect,rect.h/2,ui::INK);
    const SDL_Color color=selected?ui::ON_INK:ui::SOFT;
    ui::Symbol(icons[tab],rect.x+30,rect.y+rect.h/2,28,color);
    ui::Line({rect.x+52,rect.y,rect.w-60,rect.h},libraryTabLabel(tab),19,color);
  }
  ui::Panel(layout.settings,g_settingsFocused);
  ui::Symbol(ui::Icon::Settings,layout.settings.x+26,layout.settings.y+26,30,ui::INK);
}

static float titleHeight(){ return g_showGameTitles?27:0; }

// The places of All games and Favorites.
static ui::Grid libraryGrid(){
  const float top=ui::TOP+6;
  const SDL_FRect area{ui::Margin(),top,SW-ui::Margin()*2,SH-footerHeight()-12-top};
  int columns=g_gridColumns,rows=g_gridRows;
  if(g_launcherPortrait){
    /* Preserve the configured number of games per page, but choose the
       factorisation that gives covers the largest usable portrait footprint. */
    const int capacity=g_gridColumns*g_gridRows;
    float best=0;
    for(int candidate=1;candidate<=capacity;candidate++){
      if(capacity%candidate) continue;
      const int lines=capacity/candidate;
      const float height=std::min((area.h-(lines-1)*16)/lines-titleHeight(),(area.w-(candidate-1)*28)/candidate*3/2);
      if(height>best){ best=height; columns=candidate; rows=lines; }
    }
  }
  std::vector<bool> wide;
  for(const Game *game:g_visibleGames) wide.push_back(usesWideCard(*game));
  ui::Grid grid;
  grid.Layout(area,wide,columns,rows,titleHeight());
  return grid;
}

// The recent games are shown by five: one large, and four on wide cards beside it, or below it on an upright page.
static constexpr int RECENT_PAGE=5;
static constexpr float RECENT_TOP=118;
static float recentBottom(){ return g_launcherPortrait?SH-footerHeight()-46:RECENT_TOP+460; }
static SDL_FRect recentRect(int slot){
  constexpr float gap=18;
  const float left=ui::Margin(),width=SW-left*2,height=recentBottom()-RECENT_TOP;
  const float cardHeight=std::floor(g_launcherPortrait?(width-gap)/2*3/4:(height-gap)/2-titleHeight());
  const float cardWidth=g_launcherPortrait?(width-gap)/2:std::floor(cardHeight*4/3);
  const float cardsWidth=cardWidth*2+gap,cardsHeight=(cardHeight+titleHeight())*2+gap;
  if(slot==0) return {left,RECENT_TOP,g_launcherPortrait?width:width-cardsWidth-gap,g_launcherPortrait?height-cardsHeight-gap:height};
  const int column=(slot-1)%2,row=(slot-1)/2;
  return {left+width-cardsWidth+column*(cardWidth+gap),recentBottom()-cardsHeight+row*(cardHeight+titleHeight()+gap),cardWidth,cardHeight};
}
static int recentMove(int selection,int direction){
  const int count=(int)g_visibleGames.size(),first=selection/RECENT_PAGE*RECENT_PAGE;
  std::vector<SDL_FRect> rects;
  for(int index=first;index<std::min(count,first+RECENT_PAGE);index++) rects.push_back(recentRect(index-first));
  const int next=first+ui::Nearest(rects,selection-first,direction);
  if(next==selection&&direction==1&&first+RECENT_PAGE<count) return first+RECENT_PAGE;
  if(next==selection&&direction==-1&&first) return first-RECENT_PAGE+(g_launcherPortrait&&selection==first?0:2);
  return next;
}
// The same place on the next page (1) or the previous one (-1).
static int recentPage(int selection,int direction){
  const int count=(int)g_visibleGames.size(),page=std::clamp(selection/RECENT_PAGE+direction,0,std::max(0,count-1)/RECENT_PAGE);
  return std::clamp(page*RECENT_PAGE+selection%RECENT_PAGE,0,std::max(0,count-1));
}

static int gridHitTest(int px,int py,int selection){
  const int n=(int)g_visibleGames.size();
  if(g_libraryView==LibraryView::Recent){
    const int first=selection/RECENT_PAGE*RECENT_PAGE;
    for(int index=first;index<std::min(n,first+RECENT_PAGE);index++)
      if(ui::Contains(recentRect(index-first),(float)px,(float)py)) return index;
    return -1;
  }
  const ui::Grid grid=libraryGrid();
  const auto [first,last]=grid.PageRange(selection);
  for(int index=first;index<last;index++){
    SDL_FRect rect=grid.Cells()[index].rect;
    rect.h+=titleHeight();
    if(ui::Contains(rect,(float)px,(float)py)) return index;
  }
  return -1;
}

static void drawStar(float x,float y,float size,SDL_Color color){
  SDL_Vertex vertices[30];
  const auto point=[&](int index){
    const float radius=size/2*(index%2?0.45f:1.f),angle=index*6.2831853f/10-1.5707963f;
    return SDL_FPoint{x+std::cos(angle)*radius,y+std::sin(angle)*radius};
  };
  for(int i=0;i<10;i++){
    vertices[i*3]={{x,y},color,{0,0}};
    vertices[i*3+1]={point(i),color,{0,0}};
    vertices[i*3+2]={point(i+1),color,{0,0}};
  }
  SDL_RenderGeometry(g_ren,nullptr,vertices,30,nullptr,0);
}

static void drawGameBadges(const Game &game,const SDL_FRect &picture,bool large){
  constexpr SDL_Color back{8,14,26,225};
  const float inset=large?18:picture.w<110?6:10,size=picture.w<110?24:30;
  if(g_showRegionFlags&&game.region>0&&g_flag[game.region]){
    const float width=std::min(36.f,picture.w*.26f);
    const SDL_FRect flag{picture.x+inset,picture.y+inset,width,width*2/3};
    SDL_RenderCopyF(g_ren,g_flag[game.region],nullptr,&flag);
  }
  if(large) return;
  if(g_showCustomSettingsBadges&&game.hasCfg){
    const SDL_FRect badge{picture.x+picture.w-size-inset,picture.y+inset,size,size};
    ui::Round(badge,size/2,back);
    ui::Symbol(ui::Icon::Settings,badge.x+size/2,badge.y+size/2,size*.73f,ui::INK);
  }
  if(g_favorites.count(game.key)){
    const SDL_FRect badge{picture.x+picture.w-size-inset,picture.y+picture.h-size-inset,size,size};
    ui::Round(badge,size/2,back);
    drawStar(badge.x+size/2,badge.y+size/2,size*.6f,ui::ORANGE);
  }
}

static void drawLibraryCover(Game &game,const SDL_FRect &rect,bool selected){
  const float radius=rect.w<110?10:14;
  ensureCover(game,true);
  if(selected) ui::Ring(rect,radius);
  ui::Round(rect,radius,{22,32,52,255});
  if(game.cover){
    const Uint32 elapsed=SDL_GetTicks()-game.coverAt;
    SDL_SetTextureAlphaMod(game.cover,!g_uiAnimations||elapsed>=180?255:(Uint8)(255*elapsed/180));
    SDL_SetTextureColorMod(game.cover,255,255,255);
    if(game.coverIsRomIcon||rect.w>rect.h) drawOnCard(game,rect,radius);
    else ui::Picture(game.cover,rect,radius,false);
  } else ui::Wrapped(rect.x+10,rect.y+rect.h/2-ui::LineHeight(17),rect.w-20,tr("NO COVER"),17,2,ui::SOFT,0);
  drawGameBadges(game,rect,false);
  if(g_showGameTitles) ui::Line({rect.x-4,rect.y+rect.h+4,rect.w+8,24},game.title,16,selected?ui::INK:ui::SOFT,0,selected);
}

static SDL_FRect libraryEmptyActionRect(){ return {SW/2-150.f,SH/2+36.f,300,56}; }

static void drawLibraryEmpty(){
  const bool scanning=g_libraryScan!=nullptr&&g_games.empty();
  const char *title=scanning?"Loading game library...":g_libraryView==LibraryView::Recent?"Nothing played yet":
      g_libraryView==LibraryView::Favorites?"No favorites yet":"No games found";
  const char *description=scanning?"The first page will appear as soon as it is ready.":
      g_libraryView==LibraryView::Recent?"Games you launch appear here, most recent first.":
      g_libraryView==LibraryView::Favorites?"Mark games as favorites from their game menu.":
      "Add game folders in Settings to populate your library.";
  const float width=SW-ui::Margin()*2;
  ui::Line({ui::Margin(),SH/2-100.f,width,44},tr(title),32,ui::INK,0,false,true);
  ui::Wrapped(ui::Margin(),SH/2-46.f,width,tr(description),20,2,ui::SOFT,0);
  const SDL_FRect action=libraryEmptyActionRect();
  ui::Panel(action,!g_settingsFocused);
  ui::Line(action,tr(g_libraryView==LibraryView::All?"Settings":"All games"),20,ui::INK,0);
}

static void drawRecent(int selection){
  const int count=(int)g_visibleGames.size(),first=selection/RECENT_PAGE*RECENT_PAGE;
  for(int index=first;index<std::min(count,first+RECENT_PAGE);index++){
    Game &game=*visibleGame(index);
    const SDL_FRect rect=recentRect(index-first);
    const bool current=index==selection&&!g_settingsFocused;
    if(index==first) drawGameBadges(game,drawGameCard(game,rect,{},current),true);
    else drawLibraryCover(game,rect,current);
  }
  const int pages=(count+RECENT_PAGE-1)/RECENT_PAGE;
  for(int page=0;pages>1&&page<pages;page++)
    ui::Round({SW/2-pages*9.f+page*18,recentBottom()+24,10,10},5,page==selection/RECENT_PAGE?ui::INK:SDL_Color{180,197,216,90});
  for(int index=first+RECENT_PAGE;index<std::min(count,first+RECENT_PAGE*2);index++) ensureCover(*visibleGame(index));
}

// The library, without its hints.
static void drawLibrary(int selection){
  g_cover_budget=COVER_REQUEST_BUDGET;
  Game *selected=visibleGame(selection);
  g_backgroundTarget=selected?selected->key:std::string{};
  clearUiBackground();
  for(int direction:{-1,1}) if(Game *neighbor=visibleGame(selection+direction))
    queueCoverDecode(*neighbor,false,true);
  if(selected) ensureCover(*selected,true);
  drawLibraryHeader();
  if(g_visibleGames.empty()) drawLibraryEmpty();
  else if(g_libraryView==LibraryView::Recent) drawRecent(selection);
  else {
    const ui::Grid grid=libraryGrid();
    const auto [first,last]=grid.PageRange(selection);
    for(int index=first;index<last;index++)
      drawLibraryCover(*visibleGame(index),grid.Cells()[index].rect,index==selection&&!g_settingsFocused);
    if(last<(int)g_visibleGames.size()){
      const int end=grid.PageRange(last).second;
      for(int index=last;index<end;index++) ensureCover(*visibleGame(index));
    }
  }
  drawUpdateNotification();
}

static void renderGrid(int selection){
  drawLibrary(selection);
  if(g_settingsFocused) drawFooterHints({{"A","Open"},{"B","Back"}});
  else if(!g_visibleGames.empty()) drawFooterHints({{"A","Launch"},{"Y","Game menu"},{"+","Settings"},{"B","Quit"}});
  else drawFooterHints({{"A","Open"},{"+","Settings"},{"B","Quit"}});
  drawFadeIn(); presentUi();
}
static bool ensureDirectory(const char *path) {
  if(mkdir(path,0777)==0) return true;
  if(errno!=EEXIST) return false;
  struct stat st{};
  return stat(path,&st)==0&&S_ISDIR(st.st_mode);
}

static void cleanupLauncher() {
  // Fence the updater's SDL wake callback before any SDL object is destroyed.
  LauncherUpdate_SetWakeCallback(nullptr,nullptr);
  LauncherUpdate_Shutdown();
  // The worker may still be decoding an SD image into a software surface.  It
  // must finish before game records and SDL_image are torn down.
  stopCoverDecodeWorker();
  drastic_background_loader_destroy(g_backgroundPreviewLoader);g_backgroundPreviewLoader=nullptr;
  drastic_background_shutdown();
  drastic_background_cache_clear();
  if(g_ren) SDL_SetRenderTarget(g_ren,nullptr);
  for(auto &game:g_games) releaseGameArtwork(game);
  for(int index=1;index<4;index++){ if(g_flag[index]) SDL_DestroyTexture(g_flag[index]); g_flag[index]=nullptr; }
  ui::Shutdown();
  if(g_logo) SDL_DestroyTexture(g_logo);
  g_logo=nullptr;
  if(g_uiTarget) SDL_DestroyTexture(g_uiTarget);
  g_uiTarget=nullptr;
  closeLauncherFonts();
  g_uiFontType=PlSharedFontType_Total;
  if(g_plReady) plExit();
  g_plReady=false;
  uiAudioShutdown();
  SwitchStorage::Shutdown();
  closeController();
  if(g_ren) SDL_DestroyRenderer(g_ren);
  if(g_win) SDL_DestroyWindow(g_win);
  g_ren=nullptr; g_win=nullptr;
  if(g_imgReady) IMG_Quit();
  if(g_ttfReady) TTF_Quit();
  if(g_sdlReady) SDL_Quit();
  g_imgReady=g_ttfReady=g_sdlReady=false;
  if(g_griddbReady) griddb_global_exit();
  g_griddbReady=false;
  if(g_storageSocketReady) socketExit();
  g_storageSocketReady=false;
  if(g_romfsReady) romfsExit();
  g_romfsReady=false;
}

static int startupFailure(const char *message) {
  if(g_sdlReady) SDL_ShowSimpleMessageBox(SDL_MESSAGEBOX_ERROR,"Drastic DS Launcher",message,g_win);
  cleanupLauncher();
  /* A handled startup error is not a process crash. Returning zero prevents
     hbloader from turning it into a generic Atmosphere user-break report. */
  return 0;
}

static int earlyStartupFailure(const char *message, Result result) {
  consoleInit(nullptr);
  printf("DrasticDS_nx - early startup failure\n\n%s\n\n", message);
  printf("Result: 0x%08X (module %u, description %u)\n\n",
         result, R_MODULE(result), R_DESCRIPTION(result));
  printf("Press A to exit.");
  consoleUpdate(nullptr);

  PadState failurePad;
  padConfigureInput(1, HidNpadStyleSet_NpadStandard);
  padInitializeDefault(&failurePad);
  while(appletMainLoop()) {
    padUpdate(&failurePad);
    if(padGetButtonsDown(&failurePad)&HidNpadButton_A) break;
    svcSleepThread(16000000ULL);
  }
  consoleExit(nullptr);
  return 0;
}

static bool isAppletMode(){
  const AppletType type=appletGetAppletType();
  return type!=AppletType_Application&&type!=AppletType_SystemApplication;
}

static void runAppletInstaller(){
  enum class State { Ready,Installed,Failed };
  State state=State::Ready;
  std::string error;
  LauncherLocalization::Initialize("system");
  const SDL_FRect box=ui::PopupRect(ui::PopupWidth(900),430);
  const SDL_FRect button{box.x+60,box.y+box.h-64-44,box.w-120,64};
  const auto install=[&]{
    drawStatus(tr("Applet mode installer"),tr("Installing..."));presentUi();
    appletSetCpuBoostMode(ApmCpuBoostMode_FastLoad);
    char message[256]{};const bool installed=forwarder_create_launcher(message,sizeof(message));
    appletSetCpuBoostMode(ApmCpuBoostMode_Normal);
    state=installed?State::Installed:State::Failed;
    error=installed?std::string{}:message[0]?message:uiText("Unknown error");
    beginScreenFx();
  };
  beginScreenFx();
  while(beginUiFrame()){
    SDL_Event event;
    while(pollUiEvent(event)){
      pumpStick(event);
      int tx=0,ty=0;const TouchKind touch=touchFeed(event,&tx,&ty);
      const bool pressed=event.type==SDL_CONTROLLERBUTTONDOWN&&event.cbutton.button==BTN_CONFIRM;
      const bool touched=touch==TOUCH_TAP&&ui::Contains(button,(float)tx,(float)ty);
      if((pressed||touched)&&state==State::Installed) return;
      if(pressed||touched) install();
      else if(event.type==SDL_CONTROLLERBUTTONDOWN&&event.cbutton.button==BTN_CANCEL) return;
    }
    const bool installed=state==State::Installed,failed=state==State::Failed;
    clearUiBackground();
    fillRect(0,0,SW,SH,{6,11,21,110});
    ui::Round(box,22,ui::TILE);
    const SDL_Color color=installed?ui::GREEN:failed?ui::RED:ui::BLUE;
    ui::Round({box.x+box.w/2-38,box.y+34,76,76},38,ui::TILE_SELECTED);
    ui::Symbol(installed?ui::Icon::Check:failed?ui::Icon::Info:ui::Icon::Home,box.x+box.w/2,box.y+72,44,color);
    const float x=box.x+60,width=box.w-120;
    ui::Line({x,box.y+126,width,44},tr(installed?"HOME Menu shortcut installed.":failed?"Shortcut failed":
             "Drastic DS is running in applet mode."),27,ui::INK,0,true,true);
    ui::Wrapped(x,box.y+186,width,installed?uiText("You can close this installer and start Drastic DS from the HOME Menu."):failed?error:
                uiText("Install a HOME Menu shortcut to run it with full memory and normal performance."),20,4,ui::SOFT,0);
    const char *action=installed?"Exit":failed?"Retry":"Install";
    ui::Button(button,tr(action),true,ui::INK,installed?ui::Icon::Exit:ui::Icon::Download);
    if(installed) drawFooterHints({{"A","Exit"}});
    else drawFooterHints({{"A",action},{"B","Exit"}});
    drawFadeIn();presentUi();waitForNextUiFrame();
  }
}

int main(int argc, char **argv){
  extern std::string g_forwarderSelfPath;
  if(argc>=1&&argv[0]&&argv[0][0]) g_forwarderSelfPath=argv[0];
  g_launcherNroPath=launcherNroPath();
  std::string updateRecoveryError;
  const bool updateRecoveryOk=g_launcherNroPath.empty()||
      LauncherUpdate_RecoverInstallation(g_launcherNroPath,updateRecoveryError);
  const Result romfsResult=romfsInit();
  if(R_FAILED(romfsResult))
    return earlyStartupFailure("Could not mount the embedded launcher RomFS.",romfsResult);
  g_romfsReady=true;
  updateAutoFirmwareLanguageLabel();
  SDL_SetHint(SDL_HINT_JOYSTICK_ALLOW_BACKGROUND_EVENTS,"1");
  SDL_SetHint(SDL_HINT_RENDER_SCALE_QUALITY,"linear");
  if(SDL_Init(SDL_INIT_VIDEO|SDL_INIT_GAMECONTROLLER|SDL_INIT_AUDIO)!=0) return startupFailure("SDL initialization failed.");
  g_sdlReady=true;
  LauncherUpdate_SetWakeCallback([](void*){wakeUiFromWorker(0x55504454);},nullptr);
  uiAudioInit();
  if(TTF_Init()!=0) return startupFailure("Font initialization failed.");
  g_ttfReady=true;
  const int imageFlags=IMG_INIT_PNG|IMG_INIT_JPG;
  if((IMG_Init(imageFlags)&imageFlags)!=imageFlags) return startupFailure("Image initialization failed.");
  g_imgReady=true;
  if(appletGetOperationMode()==AppletOperationMode_Console){ SW=1920; SH=1080; }
  g_win=SDL_CreateWindow("Drastic DS",0,0,SW,SH,SDL_WINDOW_FULLSCREEN);
  if(!g_win) return startupFailure("Could not create the launcher window.");
  g_ren=SDL_CreateRenderer(g_win,-1,SDL_RENDERER_ACCELERATED|SDL_RENDERER_PRESENTVSYNC);
  if(!g_ren) return startupFailure("Could not create the launcher renderer.");
  SDL_SetRenderDrawBlendMode(g_ren,SDL_BLENDMODE_BLEND);
  {
    SDL_RendererInfo rendererInfo{};
    g_presentVsync=SDL_GetRendererInfo(g_ren,&rendererInfo)==0&&
                   (rendererInfo.flags&SDL_RENDERER_PRESENTVSYNC)!=0;
  }
  if(SDL_GetRendererOutputSize(g_ren,&SW,&SH)!=0) return startupFailure("Could not query the display size.");
  g_outputW=SW;
  g_outputH=SH;
  // Establish the 720p logical space and its scale before any font is opened:
  // reloadUiFonts() sizes its faces from g_uiScale.
  if(!configureLauncherOrientation(0))
    return startupFailure("Could not configure the launcher display.");
  ui::Init({g_ren,drawText,textWidth,textHeight});
  if(SDL_Surface *logo=IMG_Load("romfs:/logo.png")){ g_logo=SDL_CreateTextureFromSurface(g_ren,logo); SDL_FreeSurface(logo); }
  makeFlags();
  for(int index=0;index<SDL_NumJoysticks();index++) if(SDL_IsGameController(index)){ openController(index); break; }

  if(R_FAILED(plInitialize(PlServiceType_User))) return startupFailure("System font service initialization failed.");
  g_plReady=true;
  if(!reloadUiFonts()){
    LauncherLocalization::Initialize("en");
    if(!reloadUiFonts())
      return startupFailure("Could not load a usable system font.");
  }
  if(isAppletMode()){
    (void)ensureDirectory("sdmc:/switch");(void)ensureDirectory(DATA_DIR);
    runAppletInstaller();cleanupLauncher();return 0;
  }

  // First boot creates the data directories, retires legacy hosts and brings up
  // networking before the library scan. None of it drew a frame, so the console
  // sat on black for seconds. Each step now reports itself under the logo.
  bootStatus("Network");
  g_griddbReady=griddb_global_init();
  if(!g_griddbReady&&R_SUCCEEDED(socketInitializeDefault())) g_storageSocketReady=true;
  bootStatus("Library & storage");
  const char *directories[]={"sdmc:/switch",DATA_DIR,EMU_HOST_DIR,COVERS_DIR,CORES_DIR,GAMECFG_DIR,DEF_GAMEDIR,SYSTEM_DIR,USER_DIR,CACHE_DIR,
                             "sdmc:/switch/drastic/cheats","sdmc:/switch/drastic/scripts",SHADERS_DIR,
                             "sdmc:/switch/drastic/slot2","sdmc:/switch/drastic/microphone",
                             "sdmc:/switch/drastic/user/savestates","sdmc:/switch/drastic/user/backup"};
  for(const char *directory:directories) if(!ensureDirectory(directory)) return startupFailure("Could not create the Drastic DS data directories.");
  shareLsfgDll();
  bootStatus("Loading game library...");

  if(!updateRecoveryOk)
    modalMessage(tr("Update recovery failed"),{updateRecoveryError,tr("The installed launcher was left unchanged.")});

  const bool missingSystemFilesAtStartup=!userSystemFilesPresent();

  struct stat configStat{};
  bool firstRun=stat(LAUNCHER_INI,&configStat)!=0;
  storeLoad(g_global,LAUNCHER_INI);
  storeLoad(g_titles,TITLES_INI);
  storeLoad(g_recent,RECENT_INI);
  storeLoad(g_metadata,METADATA_INI);
  const bool legacyIdentityStore=storeHas(g_global,"Library/IdentityCount");
  const bool migrateIdentities=loadLibraryIdentities();
  if(legacyIdentityStore)storeRemovePrefix(g_global,"Library/Identity");
  const bool smbPathsMigrated=migrateV109SmbPaths();
  if(migrateIdentities||g_libraryIdentitiesDirty){
    saveLibraryIdentities();
    if(!storeSave(g_metadata,METADATA_INI))
      return startupFailure("Could not migrate the library identity cache.");
  }
  bool runtimeKeysRemoved=false;
  for(const char *key:{"Wrapper/CoreSo","Drastic/RomPath"})if(storeHas(g_global,key)){
    storeRemove(g_global,key);runtimeKeysRemoved=true;
  }
  loadLibraryOrganization();
  const int previousSettingsVersion=atoi(storeGet(
      g_global,"Wrapper/LauncherSettingsVersion","0"));
  bool settingsMigrated=migrateLauncherSettings(g_global)||legacyIdentityStore||
                        smbPathsMigrated||runtimeKeysRemoved;
  if(previousSettingsVersion<3&&!migrateFastForwardProfiles())
    return startupFailure("Could not migrate per-game fast-forward settings.");
  settingsMigrated=normalizeLsfgStore(g_global)||settingsMigrated;

  if(firstRun){
    g_active=&g_global;
    saveGameSources({DEF_GAMEDIR});
    storeSet(g_global,"Wrapper/SteamGridDBKey","");
    storeSet(g_global,"Wrapper/UiSounds","true");
    storeSet(g_global,"Wrapper/Language","system");
    storeSet(g_global,"Wrapper/LauncherRotation","0");
    storeSet(g_global,"Wrapper/GridColumns","6");
    storeSet(g_global,"Wrapper/GridRows","2");
    storeSet(g_global,"Wrapper/Renderer","deko3d");
    storeSet(g_global,"Wrapper/AnalogDeadzone","35");
    storeSet(g_global,"Wrapper/ShowGameTitles","true");
    storeSet(g_global,"Wrapper/ShowRegionFlags","true");
    storeSet(g_global,"Wrapper/ShowCustomSettingsBadges","true");
    storeSet(g_global,"Wrapper/UiAnimations","true");
    storeSet(g_global,"Wrapper/CheckUpdatesAtBoot","true");
    storeSet(g_global,"Wrapper/InstalledReleaseTag",LauncherUpdate_BuiltReleaseTag());
    commitAll();
    if(!storeSave(g_global,LAUNCHER_INI)) return startupFailure("Could not create launcher.ini.");
  } else {
    bool changed=settingsMigrated;
    if(!storeHas(g_global,"Wrapper/GamePathCount")){ saveGameSources(loadGameSources()); changed=true; }
    int columns=atoi(storeGet(g_global,"Wrapper/GridColumns","6"));
    int rows=atoi(storeGet(g_global,"Wrapper/GridRows","2"));
    if(columns<3||columns>8){ storeSet(g_global,"Wrapper/GridColumns","6"); changed=true; }
    if(rows<1||rows>3){ storeSet(g_global,"Wrapper/GridRows","2"); changed=true; }
    if(changed&&!storeSave(g_global,LAUNCHER_INI)) return startupFailure("Could not update launcher.ini.");
  }
  const std::string fallbackLanguage(LauncherLocalization::Preference());
  LauncherLocalization::Initialize(storeGet(g_global,"Wrapper/Language","system"));
  if(!reloadUiFonts()){
    LauncherLocalization::Initialize(fallbackLanguage);
    if(!reloadUiFonts())
      return startupFailure("Could not load a usable system font.");
    storeSet(g_global,"Wrapper/Language",fallbackLanguage.c_str());
    if(!storeSave(g_global,LAUNCHER_INI))
      return startupFailure("Could not save the launcher language fallback.");
  }
  applyLauncherAppearance();
  const int launcherRotation=atoi(
      storeGet(g_global,"Wrapper/LauncherRotation","0"));
  if(!configureLauncherOrientation(launcherRotation))
    return startupFailure("Could not create the launcher interface surface.");
  uiAudioSetEnabled(strcmp(storeGet(g_global,"Wrapper/UiSounds","true"),"false")!=0);
  if(missingSystemFilesAtStartup){
    modalMessageStatic("Nintendo DS system files required",
                       {"Nintendo DS BIOS and firmware are not bundled.","",
                        "Copy these files to /switch/drastic/system/:",
                        "nds_bios_arm7.bin", "nds_bios_arm9.bin",
                        "nds_firmware.bin"});
  }
  if(!ensureBundledShaders())
    return startupFailure("Could not install the bundled custom shaders.");
  mkdir(BACKGROUNDS_DIR,0777);
  /* Retire only the app-installed logo from earlier builds. User artwork
   * with the same filename in another folder remains available. */
  remove((std::string(BACKGROUNDS_DIR)+"/Bundled/DS Logo.png").c_str());
  remove((std::string(BACKGROUNDS_DIR)+"/Bundled/licenses/ds-logo/LICENSE").c_str());
  if(!extractTree("romfs:/backgrounds",std::string(BACKGROUNDS_DIR)+"/Bundled",false))
    return startupFailure("Could not install the bundled backgrounds.");
  startCoverDecodeWorker();

  std::string positionalForwarderPath;
  if(argc>=2&&argv[1]&&argv[1][0]&&argv[1][0]!='-'){
    const std::string candidate=normalizeLocationPath(argv[1]);
    if(!candidate.empty()&&hasGameExtension(candidate.c_str()))
      positionalForwarderPath=candidate;
  }
  const bool silentDirectForwarder=!positionalForwarderPath.empty();

  std::vector<std::string> gamePaths=loadGameSources();
  bool hasUsbSource=!silentDirectForwarder&&hasConfiguredUsbSource(gamePaths);
  const bool directForwarderUsesUsb=silentDirectForwarder&&isUsbStoragePath(positionalForwarderPath);
  const bool startupHasUsbSource=hasUsbSource||directForwarderUsesUsb;
  const std::vector<SwitchStorage::SmbShare> startupSmbShares=loadSmbSharesFromStore();
  std::atomic<bool> storageInitDone{false},storageInitCancel{false};
  std::thread storageInitWorker([&,startupHasUsbSource,startupSmbShares,positionalForwarderPath]{
    SwitchStorage::SetUsbStatusCallback(usbStatusWake,nullptr);
    if(startupHasUsbSource&&!storageInitCancel.load())SwitchStorage::InitializeUsb();
    for(const auto &share:startupSmbShares){
      if(storageInitCancel.load())break;
      const bool required=silentDirectForwarder&&
        pathAtOrBelow(positionalForwarderPath,SwitchStorage::SmbRootPath(share.id));
      if((!silentDirectForwarder&&share.autoMount)||required){
        std::string error;SwitchStorage::MountSmb(share,&error,&storageInitCancel);
      }
    }
    storageInitDone=true;wakeUiFromWorker(0x53544f52);
  });
  uint64_t usbGeneration=0;Uint32 usbRefreshAt=0;bool storageIntegrated=false;
  std::vector<std::string> initialGamePaths;
  for(const std::string &source:gamePaths)
    if(!isUsbStoragePath(source)&&source.rfind(UNAVAILABLE_USB_PREFIX,0)!=0&&
       !isConfiguredSmbStoragePath(source,startupSmbShares))
      initialGamePaths.push_back(source);
  if(!silentDirectForwarder) startGameScan(std::move(initialGamePaths),true);

  int sel=0;
  // Only follow the selected game across an incoming scan batch once the user
  // has actually picked something; otherwise a streaming batch would drag the
  // cursor around before the first input.
  bool keepLibrarySelection=false;
  bool running=true,launch=false,userExit=false;
  std::string launchKey,launchPathKey,launchLegacyKey,launchPath;
  bool launchLegacyUnique=false;
  auto selectGame=[&](Game &game){
    recordPlayed(game);
    launchKey=game.key;
    launchPathKey=game.pathKey;
    launchLegacyKey=game.legacyKey;
    launchLegacyUnique=game.legacyUnique;
    launchPath=game.path;
    launch=true;
    running=false;
  };
  auto requestExit=[&](){
    if(!confirmBoxStatic("Exit Drastic DS?",{"Active scans and network operations will be cancelled safely.","Return to the HOME Menu?"})) return;
    userExit=true;running=false;
  };

  if(silentDirectForwarder){
    g_reservedLibraryIds.clear();
    for(const auto &record:g_libraryIdentities) if(!record.retired)
      g_reservedLibraryIds.insert(record.id);
    g_claimedLibraryIds.clear();
  }
  auto prepareDirectForwarderGame=[&](const std::string &directPath)->bool{
    struct stat info{};
    if(stat(directPath.c_str(),&info)!=0||!S_ISREG(info.st_mode)) return false;

    Game game;
    game.path=directPath;
    const size_t slash=directPath.find_last_of("/\\");
    game.file=slash==std::string::npos?directPath:directPath.substr(slash+1);
    game.legacyKey=sanitize(game.file);
    readNdsMetadata(directPath,game.headerTitle,game.gameCode);
    game.pathKey=makeGameKey(game.file,directPath,game.gameCode);
    game.modified=(long long)info.st_mtime;
    game.fileSize=(long long)info.st_size;

    const char *cached=storeGet(g_metadata,game.pathKey.c_str(),"");
    long long cachedSize=0,cachedTime=0;
    unsigned long long cachedFingerprint=0;
    int consumed=0;
    if(sscanf(cached,"%lld,%lld,%llx%n",&cachedSize,&cachedTime,
              &cachedFingerprint,&consumed)==3&&cached[consumed]==0&&
       cachedSize==game.fileSize&&cachedTime==game.modified)
      game.fingerprint=(uint64_t)cachedFingerprint;
    if(!game.fingerprint) game.fingerprint=fingerprintGameFile(directPath,info);
    if(!game.fingerprint) return false;

    char metadata[96];
    snprintf(metadata,sizeof(metadata),"%lld,%lld,%016llx",game.fileSize,game.modified,
             (unsigned long long)game.fingerprint);
    storeSet(g_metadata,game.pathKey.c_str(),metadata);
    assignStableIdentity(game,false);
    game.legacyUnique=false;
    migrateGameIdentity(game);
    game.played=atoll(gameStoreGet(g_recent,game,"0"));
    game.hasCfg=gameFileExists(GAMECFG_DIR,game,".ini");
    storeSave(g_metadata,METADATA_INI);
    storeSave(g_titles,TITLES_INI);
    selectGame(game);
    return true;
  };

  bool forwarderRequested=silentDirectForwarder,forwarderMatched=false;
  bool forwarderDirectPath=silentDirectForwarder;
  std::string forwarderKey=positionalForwarderPath;
  if(forwarderDirectPath) forwarderMatched=prepareDirectForwarderGame(forwarderKey);
  if(!forwarderRequested) for(int argument=1;argument+1<argc;argument++) if(!strcmp(argv[argument],"-g")){
    forwarderRequested=true;
    forwarderKey=argv[argument+1];
    if(Game *game=findGameByKey(forwarderKey)){ selectGame(*game); forwarderMatched=true; }
    break;
  }
  if(!forwarderRequested&&g_griddbReady&&!g_launcherNroPath.empty()&&
     strcmp(storeGet(g_global,"Wrapper/CheckUpdatesAtBoot","true"),"false")!=0)
    LauncherUpdate_StartCheck(installedReleaseTag());
  bool forwarderPending=forwarderRequested&&!forwarderMatched;
  const Uint32 forwarderDeadline=forwarderPending?SDL_GetTicks()+10000:0;
  if(forwarderPending&&!usbRefreshAt) usbRefreshAt=SDL_GetTicks()+300;
  std::vector<std::string> pendingMountedSources;

  auto changeLibraryTab=[&](int tab){
    selectLibraryTab(tab,sel);keepLibrarySelection=true;
  };
  auto openLibrarySettings=[&](){
    const auto oldPaths=gamePaths;
    const std::string selected=visibleGame(sel)?visibleGame(sel)->key:std::string{};
    g_active=&g_global;runSettingsRoot(g_pad,nullptr);storeSave(g_global,LAUNCHER_INI);
    gamePaths=loadGameSources();
    if(gamePaths!=oldPaths||g_rescanAfterSettings){
      hasUsbSource=hasConfiguredUsbSource(gamePaths);
      if(hasUsbSource) SwitchStorage::InitializeUsb();
      usbGeneration=SwitchStorage::UsbStatusGeneration();usbRefreshAt=0;
      refreshConfiguredUsbSources(gamePaths);startGameScan(gamePaths,true);
      sel=0;keepLibrarySelection=false;g_rescanAfterSettings=false;
    }else{ rebuildLibraryView();sel=visibleIndexForKey(selected); }
    beginScreenFx();
  };
  auto activateLibraryEmpty=[&](){
    if(g_libraryView==LibraryView::All) openLibrarySettings();else changeLibraryTab(1);
    g_settingsFocused=false;
  };
  auto activateLibraryHeader=[&](int item){
    if(item<libraryTabCount()) changeLibraryTab(item);
    else openLibrarySettings();
    g_settingsFocused=false;
  };
  auto pageLibrary=[&](int direction){
    sel=g_libraryView==LibraryView::Recent?recentPage(sel,direction):libraryGrid().MovePage(sel,direction);
    keepLibrarySelection=true;g_settingsFocused=false;
  };
  auto moveSelection=[&](int direction){
    if(g_visibleGames.empty()) return;
    sel=g_libraryView==LibraryView::Recent?recentMove(sel,direction):libraryGrid().Move(sel,direction);
  };
  const PageScope libraryPage([&]{
    // A HOME Menu shortcut starts its game without the library.
    if(!silentDirectForwarder) drawLibrary(sel);
    else { clearUiBackground(); fillRect(0,0,SW,SH,{6,11,21,110}); }
  });

  while(running&&beginUiFrame()){
    if(g_libraryScan){
      std::string selectedKey;
      if(keepLibrarySelection&&sel>=0&&sel<(int)g_visibleGames.size())
        selectedKey=g_visibleGames[sel]->key;
      pumpGameScan();
      if(selectedKey.empty()) sel=keepLibrarySelection?sel:lastPlayedIndex();
      else{
        sel=0;
        for(size_t index=0;index<g_visibleGames.size();index++)
          if(g_visibleGames[index]->key==selectedKey){ sel=(int)index; break; }
      }
    } else pumpGameScan();
    if(!silentDirectForwarder&&!g_libraryScan&&!pendingMountedSources.empty()){
      startGameScan(std::move(pendingMountedSources),false);pendingMountedSources.clear();
    }
    if(sel>=(int)g_visibleGames.size())sel=std::max(0,(int)g_visibleGames.size()-1);
    if(storageInitDone.load()&&!storageIntegrated){
      if(storageInitWorker.joinable())storageInitWorker.join();
      storageIntegrated=true;
      usbGeneration=SwitchStorage::UsbStatusGeneration();gamePaths=loadGameSources();refreshConfiguredUsbSources(gamePaths);
      if(!silentDirectForwarder) for(const std::string &source:gamePaths)
          if(isUsbStoragePath(source)||isConfiguredSmbStoragePath(source,startupSmbShares))
            pendingMountedSources.push_back(source);
    }
    if(forwarderPending){
      if(forwarderDirectPath){
        if(prepareDirectForwarderGame(forwarderKey)) forwarderPending=false;
      }else if(Game *game=findGameByKey(forwarderKey)){
        selectGame(*game);forwarderPending=false;
      }
    }
    if(!running)break;
    pollUpdateNotification();
    if(hasUsbSource&&storageIntegrated){
      const Uint32 now=SDL_GetTicks();
      const uint64_t generation=SwitchStorage::UsbStatusGeneration();
      if(generation!=usbGeneration){ usbGeneration=generation; usbRefreshAt=now+300; }
      if(usbRefreshAt&&SDL_TICKS_PASSED(now,usbRefreshAt)){
        usbRefreshAt=0;
        const std::string selected=!g_visibleGames.empty()?g_visibleGames[sel]->key:std::string{};
        std::unordered_set<std::string> connectedUsbIds;
        for(const auto &location:SwitchStorage::ListUsbLocations())connectedUsbIds.insert(location.id);
        removeUnavailableUsbGames(connectedUsbIds);
        // Reconstruct every source from its persisted stable binding before
        // considering the new topology.  Keeping an old resolved umsN: string
        // across this boundary can silently bind it to a different disk.
        gamePaths=loadGameSources();
        refreshConfiguredUsbSources(gamePaths);
        std::vector<std::string> usbSources;for(const std::string &source:gamePaths)if(isUsbStoragePath(source))usbSources.push_back(source);
        if(!usbSources.empty())pendingMountedSources=std::move(usbSources);
        sel=0;
        if(!selected.empty()) for(size_t index=0;index<g_visibleGames.size();index++) if(g_visibleGames[index]->key==selected){ sel=(int)index; break; }
        if(forwarderPending){
          if(forwarderDirectPath){
            if(prepareDirectForwarderGame(forwarderKey)) forwarderPending=false;
          }else if(Game *game=findGameByKey(forwarderKey)){
            selectGame(*game);
            forwarderPending=false;
          }
        }
      }
      if(!running) break;
    }
    if(forwarderPending&&SDL_TICKS_PASSED(SDL_GetTicks(),forwarderDeadline)){
      forwarderPending=false;modalMessageStatic("Game not found",{"The shortcut's game is not in the current library.","","Reconnect its storage or update the game folders."});running=false;
    }
    if(forwarderPending){
      SDL_Event event;
      while(pollUiEvent(event)){
        pumpStick(event);
        if(event.type==SDL_CONTROLLERBUTTONDOWN&&event.cbutton.button==BTN_CANCEL){
          requestExit();
          break;
        }
      }
      if(!running) break;
      if(!forwarderDirectPath) renderUsbForwarderWait();
    Uint32 nextDeadline=forwarderDeadline;
    if(usbRefreshAt&&(!nextDeadline||SDL_TICKS_PASSED(nextDeadline,usbRefreshAt)))nextDeadline=usbRefreshAt;
    waitForNextUiFrame(true,nextDeadline);
      continue;
    }
    SDL_Event event; navRepeat();
    while(running&&pollUiEvent(event)){
      pumpStick(event);
      const int count=(int)g_visibleGames.size();
      sel=count?std::clamp(sel,0,count-1):0;
      if(event.type==SDL_CONTROLLERAXISMOTION&&
         (event.caxis.axis==SDL_CONTROLLER_AXIS_TRIGGERLEFT||event.caxis.axis==SDL_CONTROLLER_AXIS_TRIGGERRIGHT)){
        const size_t trigger=event.caxis.axis==SDL_CONTROLLER_AXIS_TRIGGERLEFT?0:1;
        const bool pressed=event.caxis.value>18000;
        if(pressed&&!g_libraryTriggers[trigger]) pageLibrary(trigger?1:-1);
        g_libraryTriggers[trigger]=pressed;
        continue;
      }
      int tx=0,ty=0;
      const TouchKind touch=touchFeed(event,&tx,&ty);
      if(touch==TOUCH_SWIPE_L||touch==TOUCH_SWIPE_R){
        const int direction=touch==TOUCH_SWIPE_L?1:-1;
        if(g_touch.y0<88) changeLibraryTab((libraryTabIndex()+direction+libraryTabCount())%libraryTabCount());
        else pageLibrary(direction);
        continue;
      }
      if(touch==TOUCH_SCROLL_UP||touch==TOUCH_SCROLL_DOWN){
        const int direction=touch==TOUCH_SCROLL_UP?1:-1;
        for(int step=0;step<g_touchScrollSteps;step++){
          if(g_libraryView==LibraryView::Recent) sel=std::clamp(sel+direction,0,std::max(0,count-1));
          else moveSelection(direction*2);
        }
        g_settingsFocused=false; keepLibrarySelection=true;
        continue;
      }
      if(touch==TOUCH_TAP){
        keepLibrarySelection=true;
        const int header=libraryHeaderHit(tx,ty);
        if(header>=0){ activateLibraryHeader(header); continue; }
        if(!count){
          if(ui::Contains(libraryEmptyActionRect(),(float)tx,(float)ty)) activateLibraryEmpty();
          continue;
        }
        const int hit=gridHitTest(tx,ty,sel);
        if(hit>=0){
          if(hit==sel&&!g_settingsFocused) selectGame(*visibleGame(sel));
          else sel=hit;
          g_settingsFocused=false;
        }
        continue;
      }
      if(event.type!=SDL_CONTROLLERBUTTONDOWN) continue;
      keepLibrarySelection=true;
      switch(event.cbutton.button){
        case SDL_CONTROLLER_BUTTON_DPAD_LEFT: if(!g_settingsFocused) moveSelection(-1); break;
        case SDL_CONTROLLER_BUTTON_DPAD_RIGHT: if(!g_settingsFocused) moveSelection(1); break;
        case SDL_CONTROLLER_BUTTON_DPAD_UP: {
          const int previous=sel;
          if(g_libraryView==LibraryView::Recent||!libraryGrid().OnTopRow(sel)) moveSelection(-2);
          if(sel==previous) g_settingsFocused=true;
          break;
        }
        case SDL_CONTROLLER_BUTTON_DPAD_DOWN:
          if(g_settingsFocused) g_settingsFocused=false;
          else moveSelection(2);
          break;
        case SDL_CONTROLLER_BUTTON_LEFTSHOULDER:
          changeLibraryTab((libraryTabIndex()+libraryTabCount()-1)%libraryTabCount());
          break;
        case SDL_CONTROLLER_BUTTON_RIGHTSHOULDER:
          changeLibraryTab((libraryTabIndex()+1)%libraryTabCount());
          break;
        case BTN_CONFIRM:
          if(g_settingsFocused){ openLibrarySettings(); g_settingsFocused=false; }
          else if(count) selectGame(*visibleGame(sel));
          else activateLibraryEmpty();
          break;
        case SDL_CONTROLLER_BUTTON_START: openLibrarySettings(); g_settingsFocused=false; break;
        case BTN_Y:
          if(!g_settingsFocused) if(Game *game=visibleGame(sel)){
            const std::string selectedKey=game->key;
            const int result=perGameMenu(*game,g_pad);
            if(result==1) selectGame(*game);
            else if(result==2){ startGameScan(gamePaths,true); sel=0; keepLibrarySelection=false; }
            else { applySort(); sel=visibleIndexForKey(selectedKey); }
            beginScreenFx();
          }
          break;
        case BTN_CANCEL:
          if(g_settingsFocused) g_settingsFocused=false;
          else requestExit();
          break;
      }
    }
    sel=std::clamp(sel,0,std::max(0,(int)g_visibleGames.size()-1));
    renderGrid(sel);
    waitForNextUiFrame(true,usbRefreshAt);
  }

  if(userExit&&g_ren){
    drawStatus(tr("Closing Drastic DS..."),tr("Finishing background operations safely."));
    presentUi();
  }
  storageInitCancel=true;stopGameScan();
  if(storageInitWorker.joinable())storageInitWorker.join();
  SwitchStorage::SetUsbStatusCallback(nullptr,nullptr);

  g_active=&g_global;
  if(launch) commitAll();
  storeSave(g_global,LAUNCHER_INI);
  storeSave(g_recent,RECENT_INI);

  bool willChain=false;
  std::string emulatorNro;
  if(launch&&envHasNextLoad()){
    Store effective=makeRuntimeConfig(g_global,toEmu(launchPath));
    if(!launchKey.empty()){
      std::string profile=std::string(GAMECFG_DIR)+"/"+launchKey+".ini";
      if(!regularFileExists(profile)&&!launchPathKey.empty())profile=std::string(GAMECFG_DIR)+"/"+launchPathKey+".ini";
      if(!regularFileExists(profile)&&launchLegacyUnique&&!launchLegacyKey.empty()) profile=std::string(GAMECFG_DIR)+"/"+launchLegacyKey+".ini";
      Store overrides; storeLoad(overrides,profile.c_str());
      migrateStylusMode(overrides,false);
      migrateLowLatency(overrides,storeGet(g_global,"Wrapper/Renderer","deko3d"),false);
      migrateHires3D(overrides);
      storeRemove(overrides,"Wrapper/CpuBoost");
      for(const auto &entry:overrides.kv)
        if(runtimeConfigKey(entry.k)&&!runtimeOwnedKey(entry.k))
          storeSet(effective,entry.k.c_str(),entry.v.c_str());
    }
    normalizeLsfgStore(effective);
    applyGlobalRetroAchievementsSettings(effective);
    retireDSLogoBackground(effective);
    normalizeCpuThreads(effective);
    /* Renderer remains a per-game option. The unified host reads this merged
       profile and selects Deko3D, Vulkan, native NVC0 or Zink at startup. */
    const char *configuredRenderer=storeGet(effective,"Wrapper/Renderer","deko3d");
    std::string renderer=!strcmp(configuredRenderer,"vk")?"vk":
                         !strcmp(configuredRenderer,"gl")?"gl":
                         !strcmp(configuredRenderer,"zink")?"zink":"deko3d";
    std::string shaderError;
    const bool shaderReady=validateCustomShaderSelection(
        effective,renderer,shaderError);
    std::string backgroundError;
    bool backgroundReady=true;
    const std::string background=storeGet(effective,"Wrapper/Background","");
    if(!prepareBackground(effective,backgroundError,true) &&
        !runCoverImportTask("Preparing background",backgroundValue(background.c_str()),
        [&](const std::atomic_bool &cancel){
      if(!cancel.load())backgroundReady=prepareBackground(effective,backgroundError);
    })){backgroundReady=false;backgroundError="Background preparation cancelled.";}
    appletSetCpuBoostMode(ApmCpuBoostMode_FastLoad);
    std::string coreSource="romfs:/cores/libdrastic_arm64.so";
    std::string coreDestination=std::string(CORES_DIR)+"/libdrastic_arm64.so";
    std::string emulatorSource="romfs:/emu/DrasticDS_nx.nro";
    std::string emulatorDestination=std::string(EMU_HOST_DIR)+"/DrasticDS_nx.nro";
    emulatorNro=emulatorDestination;
    // One bar across all three stages: measure every source up front and let the
    // copy loop tick it. A stage that is already current snaps to its boundary.
    const long long coreBytes=setupFileBytes(coreSource.c_str());
    const long long emulatorBytes=setupFileBytes(emulatorSource.c_str());
    const long long resourceBytes=setupFileBytes("romfs:/res/game_database.xml")+
                                  setupFileBytes("romfs:/res/usrcheat.dat");
    g_setupTotal=coreBytes+emulatorBytes+resourceBytes;
    g_setupDone=0; g_setupPct=-1; g_setupAborted=false;

    g_setupDetail=LauncherLocalization::Translate("Emulator core").data();
    bool haveCore=ensureCore(coreSource.c_str(),coreDestination.c_str(),"109");
    g_setupDone=std::max(g_setupDone,coreBytes);
    g_setupDetail=LauncherLocalization::Translate("Emulator").data();
    bool haveEmulator=ensureEmu(emulatorSource.c_str(),emulatorDestination.c_str());
    g_setupDone=std::max(g_setupDone,coreBytes+emulatorBytes);
    g_setupDetail=LauncherLocalization::Translate("Game resources").data();
    bool haveResources=ensureResources();
    g_setupDone=std::max(g_setupDone,g_setupTotal);
    if(g_setupPct>=0) setupTick(0);
    g_setupTotal=0;
    bool haveSystemFiles=userSystemFilesPresent();
    appletSetCpuBoostMode(ApmCpuBoostMode_Normal);
    storeSet(effective,"Wrapper/CoreSo",CORE_SO_PATH);
    storeSet(effective,"Drastic/RomPath",toEmu(launchPath).c_str());
    if(!launchKey.empty()){
      storeSet(effective,"Wrapper/GameKey",launchKey.c_str());
      std::string runtimeProfile=std::string("/switch/drastic/gamecfg/")+launchKey+".ini";
      storeSet(effective,"Wrapper/GameConfigPath",runtimeProfile.c_str());
    }else{
      storeRemove(effective,"Wrapper/GameKey");
      storeRemove(effective,"Wrapper/GameConfigPath");
    }
    storeRemove(effective,"Wrapper/LauncherPath");
    storeRemove(effective,"Wrapper/CpuBoost");
    const std::string launcherPath=launcherNroPath();
    if(!launcherPath.empty()) storeSet(effective,"Wrapper/LauncherPath",launcherPath.c_str());
    const bool lsfgRequested=!strcmp(
        storeGet(effective,"Wrapper/LSFGEnabled","false"),"true");
    const char *lsfgWarning=nullptr;
    if(lsfgRequested&&renderer!="vk"&&renderer!="deko3d"){
      // LSFG requires a native compute backend. Keep the user's saved
      // preference intact for supported backends, but disable it in the merged
      // launch profile when native OpenGL or Zink is selected.
      storeSet(effective,"Wrapper/LSFGEnabled","false");
    } else if(lsfgRequested&&!lsfgDllInstalled()){
      storeSet(effective,"Wrapper/LSFGEnabled","false");
      lsfgWarning="LSFG disabled: Lossless.dll is missing";
    }
    bool configSaved=storeSave(effective,EMU_INI);
    willChain=haveCore&&haveEmulator&&haveResources&&haveSystemFiles&&
              configSaved&&shaderReady&&backgroundReady;
    if(willChain&&lsfgWarning){
      modalMessage(tr("Launch warning"),{tr(lsfgWarning)});
    } else if(!willChain){
      std::string failure;
      if(!shaderReady) failure=shaderError;
      else if(!backgroundReady) failure=backgroundError;
      else if(!haveSystemFiles) failure="Missing DS BIOS/firmware in /switch/drastic/system";
      else if(!haveResources) failure="Could not extract Drastic resources (SD full?)";
      else if(!haveCore||!haveEmulator) failure="Could not extract emulator files (SD full?)";
      else failure="Could not write the launch configuration";
      modalMessage(tr("Launch failed"),{uiText(failure.c_str())});
    }
  }

  cleanupLauncher();
  if(willChain)
    envSetNextLoad(emulatorNro.c_str(),emulatorNro.c_str());
  return 0;
}
