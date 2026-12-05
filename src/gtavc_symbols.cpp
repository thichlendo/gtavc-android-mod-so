#include "gtavc_symbols.h"

#include <android/log.h>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <dlfcn.h>
#include <elf.h>
#include <link.h>
#include <string>
#include <sys/stat.h>
#include <thread>
#include <vector>

#define SYM_LOG_TAG "MyModSymbols"
#define SYM_LOGI(...) __android_log_print(ANDROID_LOG_INFO, SYM_LOG_TAG, __VA_ARGS__)
#define SYM_LOGW(...) __android_log_print(ANDROID_LOG_WARN, SYM_LOG_TAG, __VA_ARGS__)
#define SYM_LOGE(...) __android_log_print(ANDROID_LOG_ERROR, SYM_LOG_TAG, __VA_ARGS__)

GtAvcSymbols g_symbols;

namespace {

constexpr const char* kTargetLib = "libGTAVC.so";
constexpr const char* kLogPath =
    "/storage/emulated/0/Android/data/com.rockstargames.gtavc/files/mymod_symbols.log";

struct DynSymRecord {
    std::string name;
    void* address = nullptr;
    uintptr_t offset = 0;
};

struct PhdrScanCtx {
    uintptr_t baseAddr = 0;
    std::vector<DynSymRecord> symbols;
    bool found = false;
};

bool endsWith(const char* str, const char* suffix) {
    if (!str || !suffix) return false;
    size_t slen = std::strlen(str);
    size_t suflen = std::strlen(suffix);
    if (suflen > slen) return false;
    return std::strcmp(str + slen - suflen, suffix) == 0;
}

uint32_t getSymCountFromGnuHash(const uint32_t* gnuHash) {
    if (!gnuHash) return 0;
    uint32_t nbuckets = gnuHash[0];
    uint32_t symoffset = gnuHash[1];
    uint32_t bloomSize = gnuHash[2];
    // On 32-bit ELF (armeabi-v7a), bloom words are uint32_t
    const uint32_t* buckets = gnuHash + 4 + bloomSize;
    const uint32_t* chains = buckets + nbuckets;

    uint32_t maxSymIdx = 0;
    for (uint32_t i = 0; i < nbuckets; ++i) {
        if (buckets[i] > maxSymIdx) {
            maxSymIdx = buckets[i];
        }
    }
    if (maxSymIdx < symoffset) {
        return symoffset;
    }

    uint32_t idx = maxSymIdx;
    while (true) {
        uint32_t chainVal = chains[idx - symoffset];
        ++idx;
        if (chainVal & 1u) {
            break;
        }
    }
    return idx;
}

int phdrCallback(struct dl_phdr_info* info, size_t /*size*/, void* data) {
    auto* ctx = static_cast<PhdrScanCtx*>(data);
    if (!info || !info->dlpi_name || !endsWith(info->dlpi_name, kTargetLib)) {
        return 0;
    }

    ctx->found = true;
    ctx->baseAddr = static_cast<uintptr_t>(info->dlpi_addr);

    const ElfW(Dyn)* dyn = nullptr;
    for (int i = 0; i < info->dlpi_phnum; ++i) {
        if (info->dlpi_phdr[i].p_type == PT_DYNAMIC) {
            dyn = reinterpret_cast<const ElfW(Dyn)*>(
                ctx->baseAddr + info->dlpi_phdr[i].p_vaddr);
            break;
        }
    }
    if (!dyn) {
        return 1;
    }

    const ElfW(Sym)* symtab = nullptr;
    const char* strtab = nullptr;
    const uint32_t* sysvHash = nullptr;
    const uint32_t* gnuHash = nullptr;
    size_t strsz = 0;

    for (const ElfW(Dyn)* d = dyn; d->d_tag != DT_NULL; ++d) {
        uintptr_t ptr = d->d_un.d_ptr;
        // On Android, dynamic pointers may be relocated or relative to baseAddr
        auto resolveDynPtr = [base = ctx->baseAddr](uintptr_t p) -> uintptr_t {
            if (p == 0) return 0;
            return (p < base) ? (base + p) : p;
        };
        switch (d->d_tag) {
            case DT_SYMTAB:
                symtab = reinterpret_cast<const ElfW(Sym)*>(resolveDynPtr(ptr));
                break;
            case DT_STRTAB:
                strtab = reinterpret_cast<const char*>(resolveDynPtr(ptr));
                break;
            case DT_STRSZ:
                strsz = static_cast<size_t>(d->d_un.d_val);
                break;
            case DT_HASH:
                sysvHash = reinterpret_cast<const uint32_t*>(resolveDynPtr(ptr));
                break;
            case DT_GNU_HASH:
                gnuHash = reinterpret_cast<const uint32_t*>(resolveDynPtr(ptr));
                break;
            default:
                break;
        }
    }

    if (!symtab || !strtab) {
        return 1;
    }

    uint32_t symCount = 0;
    if (sysvHash) {
        symCount = sysvHash[1]; // nchain
    } else if (gnuHash) {
        symCount = getSymCountFromGnuHash(gnuHash);
    }

    // Safety cap to avoid runaway memory reads on malformed headers
    if (symCount > 250000) symCount = 250000;

    ctx->symbols.reserve(symCount / 4);
    for (uint32_t i = 0; i < symCount; ++i) {
        const ElfW(Sym)& sym = symtab[i];
        if (sym.st_shndx == SHN_UNDEF || sym.st_value == 0) continue;
        if (strsz > 0 && sym.st_name >= strsz) continue;

        const char* name = strtab + sym.st_name;
        if (!name || name[0] == '\0') continue;

        DynSymRecord rec;
        rec.name = name;
        rec.offset = static_cast<uintptr_t>(sym.st_value);
        rec.address = reinterpret_cast<void*>(ctx->baseAddr + sym.st_value);
        ctx->symbols.push_back(std::move(rec));
    }

    return 1;
}

bool containsAll(const std::string& haystack, const std::vector<const char*>& needles) {
    for (const char* n : needles) {
        if (haystack.find(n) == std::string::npos) {
            return false;
        }
    }
    return true;
}

bool resolveSymbol(
    GtAvcSymbolEntry& out,
    const char* logicalName,
    void* dlHandle,
    const PhdrScanCtx& scan,
    const std::vector<const char*>& exactCandidates,
    const std::vector<std::vector<const char*>>& tokenPatterns,
    const std::vector<const char*>& forbiddenTokens = {}) {

    out.logicalName = logicalName;
    out.address = nullptr;
    out.offset = 0;
    out.mangledName.clear();

    // 1. Try exact dlsym candidates first (fastest & most precise)
    if (dlHandle) {
        for (const char* cand : exactCandidates) {
            void* addr = dlsym(dlHandle, cand);
            if (addr) {
                out.address = addr;
                out.mangledName = cand;
                if (scan.baseAddr && reinterpret_cast<uintptr_t>(addr) >= scan.baseAddr) {
                    out.offset = reinterpret_cast<uintptr_t>(addr) - scan.baseAddr;
                }
                return true;
            }
        }
    }

    // 2. Fall back to .dynsym pattern scanning across APK versions (v1.09 - v1.12)
    for (const auto& pattern : tokenPatterns) {
        for (const auto& rec : scan.symbols) {
            if (!containsAll(rec.name, pattern)) continue;
            bool blocked = false;
            for (const char* bad : forbiddenTokens) {
                if (rec.name.find(bad) != std::string::npos) {
                    blocked = true;
                    break;
                }
            }
            if (blocked) continue;

            // Verify with dlsym when possible to respect RTLD symbol interposition / thumb bit
            void* verified = dlHandle ? dlsym(dlHandle, rec.name.c_str()) : nullptr;
            out.address = verified ? verified : rec.address;
            out.mangledName = rec.name;
            out.offset = rec.offset;
            return true;
        }
    }

    return false;
}

void ensureParentDir(const char* filePath) {
    std::string path(filePath);
    size_t pos = path.find_last_of('/');
    if (pos == std::string::npos) return;
    std::string dir = path.substr(0, pos);
    for (size_t i = 1; i < dir.size(); ++i) {
        if (dir[i] == '/') {
            std::string sub = dir.substr(0, i);
            mkdir(sub.c_str(), 0755);
        }
    }
    mkdir(dir.c_str(), 0755);
}

} // namespace

bool InitGtAvcSymbols() {
    SYM_LOGI("Waiting for %s to load...", kTargetLib);

    void* handle = nullptr;
    PhdrScanCtx scan;

    // Poll up to 60 seconds for libGTAVC.so to be loaded by the game
    for (int attempt = 0; attempt < 240; ++attempt) {
        scan.found = false;
        scan.symbols.clear();
        dl_iterate_phdr(phdrCallback, &scan);

        if (scan.found) {
            handle = dlopen(kTargetLib, RTLD_NOW | RTLD_NOLOAD);
            if (!handle) {
                handle = dlopen(kTargetLib, RTLD_NOW);
            }
            if (handle) {
                break;
            }
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(250));
    }

    if (!scan.found || !handle) {
        SYM_LOGE("Timed out waiting for %s", kTargetLib);
        return false;
    }

    g_symbols.baseAddress = scan.baseAddr;
    g_symbols.dlHandle = handle;
    g_symbols.totalDynSymsScanned = scan.symbols.size();

    SYM_LOGI("Loaded %s at base=0x%08x, scanned %zu dynamic symbols",
             kTargetLib,
             static_cast<unsigned>(scan.baseAddr),
             scan.symbols.size());

    // Resolve all required symbols
    resolveSymbol(g_symbols.ms_fTimeScale, "CTimer::ms_fTimeScale", handle, scan,
        {"_ZN6CTimer13ms_fTimeScaleE"},
        {{"6CTimer", "ms_fTimeScale"}});

    resolveSymbol(g_symbols.worldPlayers, "CWorld::Players", handle, scan,
        {"_ZN6CWorld7PlayersE"},
        {{"6CWorld", "7PlayersE"}});

    resolveSymbol(g_symbols.findPlayerPed, "FindPlayerPed", handle, scan,
        {"_Z13FindPlayerPedv", "_Z13FindPlayerPedi"},
        {{"FindPlayerPed"}});

    resolveSymbol(g_symbols.findPlayerVehicle, "FindPlayerVehicle", handle, scan,
        {"_Z17FindPlayerVehiclev", "_Z17FindPlayerVehicleib", "_Z17FindPlayerVehiclei"},
        {{"FindPlayerVehicle"}});

    resolveSymbol(g_symbols.pedGiveWeapon, "CPed::GiveWeapon", handle, scan,
        {"_ZN4CPed10GiveWeaponE11eWeaponTypejb", "_ZN4CPed10GiveWeaponE11eWeaponTypeib"},
        {{"4CPed", "10GiveWeaponE"}});

    resolveSymbol(g_symbols.pedSetCurrentWeapon, "CPed::SetCurrentWeapon", handle, scan,
        {"_ZN4CPed16SetCurrentWeaponE11eWeaponType", "_ZN4CPed16SetCurrentWeaponEi"},
        {{"4CPed", "16SetCurrentWeaponE11eWeaponType"}, {"4CPed", "16SetCurrentWeaponE"}});

    resolveSymbol(g_symbols.requestModel, "CStreaming::RequestModel", handle, scan,
        {"_ZN10CStreaming12RequestModelEii"},
        {{"10CStreaming", "12RequestModelE"}});

    resolveSymbol(g_symbols.loadAllRequestedModels, "CStreaming::LoadAllRequestedModels", handle, scan,
        {"_ZN10CStreaming22LoadAllRequestedModelsEb"},
        {{"10CStreaming", "22LoadAllRequestedModelsE"}});

    resolveSymbol(g_symbols.createCarForScript, "CCarCtrl::CreateCarForScript", handle, scan,
        {"_ZN8CCarCtrl18CreateCarForScriptEi7CVectorh", "_ZN8CCarCtrl18CreateCarForScriptEi7CVectorb"},
        {{"8CCarCtrl", "18CreateCarForScriptE"}});

    resolveSymbol(g_symbols.worldAdd, "CWorld::Add", handle, scan,
        {"_ZN6CWorld3AddEP7CEntity"},
        {{"6CWorld", "3AddEP7CEntity"}});

    // Subtitle functions
    resolveSymbol(g_symbols.messagesAddMessage, "CMessages::AddMessage", handle, scan,
        {"_ZN9CMessages10AddMessageEPtjt", "_ZN9CMessages10AddMessageEPtjj"},
        {{"9CMessages", "10AddMessageE"}},
        {"WithNumber", "WithString", "JumpQ", "Soon"});

    resolveSymbol(g_symbols.messagesAddMessageJumpQ, "CMessages::AddMessageJumpQ", handle, scan,
        {"_ZN9CMessages15AddMessageJumpQEPtjt", "_ZN9CMessages15AddMessageJumpQEPtjj"},
        {{"9CMessages", "15AddMessageJumpQE"}},
        {"WithNumber", "WithString"});

    resolveSymbol(g_symbols.messagesAddBigMessage, "CMessages::AddBigMessage", handle, scan,
        {"_ZN9CMessages13AddBigMessageEPtjt", "_ZN9CMessages13AddBigMessageEPtjj"},
        {{"9CMessages", "13AddBigMessageE"}},
        {"WithNumber", "Q"});

    resolveSymbol(g_symbols.hudSetMessage, "CHud::SetMessage", handle, scan,
        {"_ZN4CHud10SetMessageEPt"},
        {{"4CHud", "10SetMessageE"}});

    resolveSymbol(g_symbols.hudSetHelpMessage, "CHud::SetHelpMessage", handle, scan,
        {"_ZN4CHud14SetHelpMessageEPtbb", "_ZN4CHud14SetHelpMessageEPtbbb"},
        {{"4CHud", "14SetHelpMessageE"}});

    // Game loop & mission script state
    resolveSymbol(g_symbols.gameProcess, "CGame::Process", handle, scan,
        {"_ZN5CGame7ProcessEv"},
        {{"5CGame", "7ProcessEv"}});

    resolveSymbol(g_symbols.timerUpdate, "CTimer::Update", handle, scan,
        {"_ZN6CTimer6UpdateEv"},
        {{"6CTimer", "6UpdateEv"}});

    resolveSymbol(g_symbols.onAMissionFlag, "CTheScripts::OnAMissionFlag", handle, scan,
        {"_ZN11CTheScripts14OnAMissionFlagE"},
        {{"11CTheScripts", "14OnAMissionFlagE"}});

    resolveSymbol(g_symbols.scriptSpace, "CTheScripts::ScriptSpace", handle, scan,
        {"_ZN11CTheScripts11ScriptSpaceE"},
        {{"11CTheScripts", "11ScriptSpaceE"}});

    resolveSymbol(g_symbols.pActiveScripts, "CTheScripts::pActiveScripts", handle, scan,
        {"_ZN11CTheScripts14pActiveScriptsE"},
        {{"11CTheScripts", "14pActiveScriptsE"}});

    DumpGtAvcSymbolsLog();
    return true;
}

void DumpGtAvcSymbolsLog() {
    ensureParentDir(kLogPath);
    FILE* f = std::fopen(kLogPath, "w");

    const GtAvcSymbolEntry* entries[] = {
        &g_symbols.ms_fTimeScale,
        &g_symbols.worldPlayers,
        &g_symbols.findPlayerPed,
        &g_symbols.findPlayerVehicle,
        &g_symbols.pedGiveWeapon,
        &g_symbols.pedSetCurrentWeapon,
        &g_symbols.requestModel,
        &g_symbols.loadAllRequestedModels,
        &g_symbols.createCarForScript,
        &g_symbols.worldAdd,
        &g_symbols.messagesAddMessage,
        &g_symbols.messagesAddMessageJumpQ,
        &g_symbols.messagesAddBigMessage,
        &g_symbols.hudSetMessage,
        &g_symbols.hudSetHelpMessage,
        &g_symbols.gameProcess,
        &g_symbols.timerUpdate,
        &g_symbols.onAMissionFlag,
        &g_symbols.scriptSpace,
        &g_symbols.pActiveScripts,
    };

    auto logLine = [&](const char* line) {
        SYM_LOGI("%s", line);
        if (f) {
            std::fprintf(f, "%s\n", line);
        }
    };

    char buf[512];
    std::snprintf(buf, sizeof(buf),
        "=== libMyMod.so Symbol Report ===\n"
        "Target: %s\n"
        "Base Address: 0x%08x\n"
        "Total .dynsym Scanned: %zu\n"
        "------------------------------------------------------------",
        kTargetLib,
        static_cast<unsigned>(g_symbols.baseAddress),
        g_symbols.totalDynSymsScanned);
    logLine(buf);

    int foundCount = 0;
    for (const GtAvcSymbolEntry* e : entries) {
        if (e->address) ++foundCount;
        std::snprintf(buf, sizeof(buf),
            "[%-9s] %-34s | addr=0x%08x | off=0x%08x | hook=%s | sym=%s",
            e->address ? "FOUND" : "NOT_FOUND",
            e->logicalName,
            static_cast<unsigned>(reinterpret_cast<uintptr_t>(e->address)),
            static_cast<unsigned>(e->offset),
            e->hooked ? "YES" : "NO",
            e->mangledName.empty() ? "-" : e->mangledName.c_str());
        logLine(buf);
    }

    std::snprintf(buf, sizeof(buf),
        "------------------------------------------------------------\n"
        "Summary: %d / %zu symbols resolved.",
        foundCount, sizeof(entries) / sizeof(entries[0]));
    logLine(buf);

    if (f) {
        std::fclose(f);
    } else {
        SYM_LOGW("Could not open %s for writing (storage permission or path unavailable)", kLogPath);
    }
}
