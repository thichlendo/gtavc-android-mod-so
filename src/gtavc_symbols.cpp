#include "gtavc_symbols.h"
#include "mymod_logger.h"

#include <atomic>
#include <cctype>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <dlfcn.h>
#include <elf.h>
#include <link.h>
#include <string>
#include <thread>
#include <vector>

GtAvcSymbols g_symbols;

namespace {

constexpr const char* kTargetLib = "libGTAVC.so";
std::atomic<bool> g_gtavcLoaded{false};

struct DynSymRecord {
    std::string name;
    void* address = nullptr;
    uintptr_t offset = 0;
    size_t symSize = 0;
    uint8_t symType = 0;
};

struct PhdrScanCtx {
    uintptr_t mapsBaseHint = 0;
    std::string mapsPathHint;
    uintptr_t baseAddr = 0;
    std::string loadedPath;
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

bool startsWith(const std::string& s, const char* prefix) {
    if (!prefix) return false;
    size_t plen = std::strlen(prefix);
    return s.size() >= plen && s.compare(0, plen, prefix) == 0;
}

// Finds libGTAVC.so base address and full path from /proc/self/maps.
// Crucial on Android when libGTAVC.so has DT_SONAME = ".so" (as in v1.07).
bool findTargetInProcMaps(uintptr_t& outBase, std::string& outPath) {
    outBase = 0;
    outPath.clear();
    FILE* f = std::fopen("/proc/self/maps", "r");
    if (!f) return false;

    char line[1024];
    while (std::fgets(line, sizeof(line), f)) {
        if (!std::strstr(line, kTargetLib)) continue;

        unsigned long start = 0;
        unsigned long end = 0;
        unsigned long offset = 0;
        char perms[8] = {};
        if (std::sscanf(line, "%lx-%lx %7s %lx", &start, &end, perms, &offset) == 4) {
            if (offset == 0 && perms[0] == 'r') {
                outBase = static_cast<uintptr_t>(start);
                const char* pathStart = std::strchr(line, '/');
                if (pathStart) {
                    outPath = pathStart;
                    while (!outPath.empty() &&
                           (outPath.back() == '\n' || outPath.back() == '\r' || outPath.back() == ' ')) {
                        outPath.pop_back();
                    }
                }
                std::fclose(f);
                return true;
            }
        }
    }

    std::fclose(f);
    return false;
}

uint32_t getSymCountFromGnuHash(const uint32_t* gnuHash) {
    if (!gnuHash) return 0;
    uint32_t nbuckets = gnuHash[0];
    uint32_t symoffset = gnuHash[1];
    uint32_t bloomSize = gnuHash[2];
    if (nbuckets == 0 || nbuckets > 1000000 || bloomSize > 1000000) return 0;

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
    uint32_t guard = 0;
    while (guard++ < 250000) {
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
    if (!info) return 0;

    bool nameMatch = (info->dlpi_name && endsWith(info->dlpi_name, kTargetLib));
    bool addrMatch = (ctx->mapsBaseHint != 0 && static_cast<uintptr_t>(info->dlpi_addr) == ctx->mapsBaseHint);
    if (!nameMatch && !addrMatch) {
        return 0;
    }

    ctx->found = true;
    ctx->baseAddr = static_cast<uintptr_t>(info->dlpi_addr);
    if (!ctx->mapsPathHint.empty()) {
        ctx->loadedPath = ctx->mapsPathHint;
    } else if (info->dlpi_name) {
        ctx->loadedPath = info->dlpi_name;
    }

    const ElfW(Dyn)* dyn = nullptr;
    uintptr_t maxLoadEnd = 0;
    for (int i = 0; i < info->dlpi_phnum; ++i) {
        const auto& ph = info->dlpi_phdr[i];
        if (ph.p_type == PT_LOAD) {
            uintptr_t segEnd = static_cast<uintptr_t>(ph.p_vaddr + ph.p_memsz);
            if (segEnd > maxLoadEnd) maxLoadEnd = segEnd;
        } else if (ph.p_type == PT_DYNAMIC) {
            dyn = reinterpret_cast<const ElfW(Dyn)*>(ctx->baseAddr + ph.p_vaddr);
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

    auto resolveDynPtr = [base = ctx->baseAddr, maxLoadEnd](uintptr_t p) -> uintptr_t {
        if (p == 0) return 0;
        if (p < maxLoadEnd) return base + p;
        return (p < base) ? (base + p) : p;
    };

    for (const ElfW(Dyn)* d = dyn; d->d_tag != DT_NULL; ++d) {
        uintptr_t ptr = d->d_un.d_ptr;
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
        rec.symSize = static_cast<size_t>(sym.st_size);
        rec.symType = static_cast<uint8_t>(ELF32_ST_TYPE(sym.st_info));
        ctx->symbols.push_back(std::move(rec));
    }

    return 1;
}

const DynSymRecord* findDynSymByName(const PhdrScanCtx& scan, const char* name) {
    for (const auto& rec : scan.symbols) {
        if (rec.name == name) return &rec;
    }
    return nullptr;
}

bool resolveSymbol(
    GtAvcSymbolEntry& out,
    const char* logicalName,
    bool expectFunction,
    void* dlHandle,
    const PhdrScanCtx& scan,
    const std::vector<const char*>& exactCandidates,
    const std::vector<const char*>& exactPrefixes,
    const std::vector<const char*>& forbiddenTokens = {}) {

    out.logicalName = logicalName;
    out.address = nullptr;
    out.offset = 0;
    out.symSize = 0;
    out.symType = 0;
    out.mangledName.clear();
    out.sig = {};

    // 1. Try exact candidates via ELF .dynsym first (immune to DT_SONAME=".so" issues) + dlsym cross-check
    for (const char* cand : exactCandidates) {
        const DynSymRecord* rec = findDynSymByName(scan, cand);
        void* dlAddr = dlHandle ? dlsym(dlHandle, cand) : nullptr;

        if (rec) {
            if (expectFunction && rec->symType != STT_NOTYPE && rec->symType != STT_FUNC) {
                continue;
            }
            out.address = dlAddr ? dlAddr : rec->address;
            out.mangledName = cand;
            out.offset = rec->offset;
            out.symSize = rec->symSize;
            out.symType = rec->symType;
            if (expectFunction) {
                out.sig = ParseMangledSignature(out.mangledName);
            }
            return true;
        }
        if (dlAddr) {
            out.address = dlAddr;
            out.mangledName = cand;
            if (scan.baseAddr && reinterpret_cast<uintptr_t>(dlAddr) >= scan.baseAddr) {
                out.offset = reinterpret_cast<uintptr_t>(dlAddr) - scan.baseAddr;
            }
            if (expectFunction) {
                out.sig = ParseMangledSignature(out.mangledName);
            }
            return true;
        }
    }

    // 2. Fall back to strict prefix scanning over .dynsym across APK versions (v1.07 - v1.12)
    for (const char* prefix : exactPrefixes) {
        for (const auto& rec : scan.symbols) {
            if (!startsWith(rec.name, prefix)) continue;
            if (expectFunction && rec.symType != STT_NOTYPE && rec.symType != STT_FUNC) continue;

            bool blocked = false;
            for (const char* bad : forbiddenTokens) {
                if (rec.name.find(bad) != std::string::npos) {
                    blocked = true;
                    break;
                }
            }
            if (blocked) continue;

            void* verified = dlHandle ? dlsym(dlHandle, rec.name.c_str()) : nullptr;
            out.address = verified ? verified : rec.address;
            out.mangledName = rec.name;
            out.offset = rec.offset;
            out.symSize = rec.symSize;
            out.symType = rec.symType;
            if (expectFunction) {
                out.sig = ParseMangledSignature(out.mangledName);
            }
            return true;
        }
    }

    return false;
}

bool skipItaniumNameOrNested(const std::string& s, size_t& pos) {
    if (pos >= s.size()) return false;
    if (s[pos] == 'N') {
        ++pos;
        while (pos < s.size() && (s[pos] == 'K' || s[pos] == 'V' || s[pos] == 'r')) ++pos;
        while (pos < s.size() && s[pos] != 'E') {
            if (!std::isdigit(static_cast<unsigned char>(s[pos]))) {
                return false;
            }
            size_t len = 0;
            while (pos < s.size() && std::isdigit(static_cast<unsigned char>(s[pos]))) {
                len = len * 10 + static_cast<size_t>(s[pos] - '0');
                ++pos;
            }
            if (len == 0 || pos + len > s.size()) return false;
            pos += len;
        }
        if (pos >= s.size() || s[pos] != 'E') return false;
        ++pos; // consume 'E'
        return true;
    }
    if (std::isdigit(static_cast<unsigned char>(s[pos]))) {
        size_t len = 0;
        while (pos < s.size() && std::isdigit(static_cast<unsigned char>(s[pos]))) {
            len = len * 10 + static_cast<size_t>(s[pos] - '0');
            ++pos;
        }
        if (len == 0 || pos + len > s.size()) return false;
        pos += len;
        return true;
    }
    return false;
}

} // namespace

const char* TextEncodingName(TextParamEncoding enc) {
    switch (enc) {
        case TextParamEncoding::Ucs2:   return "uint16_t*(UCS2)";
        case TextParamEncoding::Utf8:   return "char*(ASCII/UTF8)";
        case TextParamEncoding::Wide32: return "wchar_t*(UTF32)";
        default:                        return "unknown";
    }
}

MangledSignatureInfo ParseMangledSignature(const std::string& mangledName) {
    MangledSignatureInfo info;
    if (mangledName.size() < 4 || mangledName[0] != '_' || mangledName[1] != 'Z') {
        return info;
    }

    size_t pos = 2;
    if (!skipItaniumNameOrNested(mangledName, pos)) {
        return info;
    }

    if (pos >= mangledName.size()) {
        return info;
    }

    info.rawSuffix = mangledName.substr(pos);

    if (info.rawSuffix == "v") {
        info.valid = true;
        info.paramCount = 0;
        info.allScalarOrPtr = true;
        return info;
    }

    bool allScalar = true;
    int count = 0;
    std::vector<bool> prevWasPtr;

    size_t i = pos;
    while (i < mangledName.size()) {
        char c = mangledName[i];

        if (c == 'P') {
            ++i;
            while (i < mangledName.size() &&
                   (mangledName[i] == 'K' || mangledName[i] == 'V' || mangledName[i] == 'r')) {
                ++i;
            }
            if (i >= mangledName.size()) {
                allScalar = false;
                break;
            }

            char pointee = mangledName[i];
            if (count == 0) {
                if (pointee == 't') {
                    info.firstParamText = TextParamEncoding::Ucs2;
                } else if (pointee == 'c') {
                    info.firstParamText = TextParamEncoding::Utf8;
                } else if (pointee == 'w') {
                    info.firstParamText = TextParamEncoding::Wide32;
                }
            }

            if (pointee == 'P') {
                while (i < mangledName.size() &&
                       (mangledName[i] == 'P' || mangledName[i] == 'K' ||
                        mangledName[i] == 'V' || mangledName[i] == 'r')) {
                    ++i;
                }
                if (i >= mangledName.size()) { allScalar = false; break; }
                if (mangledName[i] == 'N' || std::isdigit(static_cast<unsigned char>(mangledName[i]))) {
                    if (!skipItaniumNameOrNested(mangledName, i)) { allScalar = false; break; }
                } else {
                    ++i;
                }
            } else if (pointee == 'N' || std::isdigit(static_cast<unsigned char>(pointee))) {
                if (!skipItaniumNameOrNested(mangledName, i)) {
                    allScalar = false;
                    break;
                }
            } else if (pointee == 'S') {
                ++i;
                while (i < mangledName.size() && mangledName[i] != '_') ++i;
                if (i < mangledName.size()) ++i;
            } else {
                ++i;
            }

            prevWasPtr.push_back(true);
            ++count;
            continue;
        }

        if (c == 'b' || c == 'c' || c == 'a' || c == 'h' ||
            c == 's' || c == 't' || c == 'i' || c == 'j' ||
            c == 'l' || c == 'm' || c == 'w') {
            ++i;
            prevWasPtr.push_back(false);
            ++count;
            continue;
        }

        // Enum / named type (e.g., 11eWeaponType) passed as 32-bit int in ARM32 AAPCS
        if (std::isdigit(static_cast<unsigned char>(c))) {
            size_t save = i;
            if (skipItaniumNameOrNested(mangledName, i)) {
                prevWasPtr.push_back(false);
                ++count;
                continue;
            }
            i = save;
            allScalar = false;
            break;
        }

        if (c == 'S') {
            ++i;
            bool hasDigits = false;
            while (i < mangledName.size() && mangledName[i] != '_') {
                hasDigits = true;
                ++i;
            }
            if (i >= mangledName.size() || mangledName[i] != '_') {
                allScalar = false;
                break;
            }
            ++i;
            bool safeSub = false;
            for (bool p : prevWasPtr) {
                if (p) { safeSub = true; break; }
            }
            if (!safeSub && hasDigits) {
                allScalar = false;
            }
            ++count;
            continue;
        }

        allScalar = false;
        break;
    }

    info.valid = (i == mangledName.size()) && (count > 0);
    info.paramCount = count;
    info.allScalarOrPtr = info.valid && allScalar;
    return info;
}

bool IsGtAvcLibLoaded() {
    return g_gtavcLoaded.load(std::memory_order_acquire);
}

bool InitGtAvcSymbols() {
    MyModLogStep("SYM_WAIT", "Waiting for %s to be loaded...", kTargetLib);

    void* handle = nullptr;
    PhdrScanCtx scan;

    // Poll up to 60 seconds for libGTAVC.so to be loaded by the game
    for (int attempt = 0; attempt < 240; ++attempt) {
        scan.found = false;
        scan.symbols.clear();
        findTargetInProcMaps(scan.mapsBaseHint, scan.mapsPathHint);
        dl_iterate_phdr(phdrCallback, &scan);

        if (scan.found && !scan.symbols.empty()) {
            // Try real full path first (critical because libGTAVC.so v1.07 has DT_SONAME=".so")
            if (!scan.loadedPath.empty()) {
                handle = dlopen(scan.loadedPath.c_str(), RTLD_NOW | RTLD_NOLOAD);
            }
            if (!handle) {
                handle = dlopen(kTargetLib, RTLD_NOW | RTLD_NOLOAD);
            }
            if (!handle && !scan.loadedPath.empty()) {
                handle = dlopen(scan.loadedPath.c_str(), RTLD_NOW);
            }
            if (!handle) {
                handle = dlopen(kTargetLib, RTLD_NOW);
            }
            // Proceed even if dlopen returns nullptr because ELF .dynsym scan already has exact addresses!
            break;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(250));
    }

    if (!scan.found || scan.symbols.empty()) {
        MyModLogStep("SYM_TIMEOUT", "Timed out waiting for %s", kTargetLib);
        return false;
    }

    g_symbols.baseAddress = scan.baseAddr;
    g_symbols.dlHandle = handle;
    g_symbols.totalDynSymsScanned = scan.symbols.size();
    MyModSetTargetLibBase(scan.baseAddr);
    g_gtavcLoaded.store(true, std::memory_order_release);

    MyModLogStep("LIB_FOUND", "Found %s path=%s base=0x%08x dynsyms=%zu dlHandle=%p",
                 kTargetLib,
                 scan.loadedPath.c_str(),
                 static_cast<unsigned>(scan.baseAddr),
                 scan.symbols.size(),
                 handle);

    // 1. Core game loop & timer
    resolveSymbol(g_symbols.gameProcess, "CGame::Process", true, handle, scan,
        {"_ZN5CGame7ProcessEv"},
        {"_ZN5CGame7ProcessEv"});

    resolveSymbol(g_symbols.timerUpdate, "CTimer::Update", true, handle, scan,
        {"_ZN6CTimer6UpdateEv"},
        {"_ZN6CTimer6UpdateEv"});

    resolveSymbol(g_symbols.ms_fTimeScale, "CTimer::ms_fTimeScale", false, handle, scan,
        {"_ZN6CTimer13ms_fTimeScaleE"},
        {"_ZN6CTimer13ms_fTimeScaleE"});

    resolveSymbol(g_symbols.ms_fTimeStep, "CTimer::ms_fTimeStep", false, handle, scan,
        {"_ZN6CTimer12ms_fTimeStepE"},
        {"_ZN6CTimer12ms_fTimeStepE"});

    // 2. Player & world
    resolveSymbol(g_symbols.worldPlayers, "CWorld::Players", false, handle, scan,
        {"_ZN6CWorld7PlayersE"},
        {"_ZN6CWorld7PlayersE"});

    resolveSymbol(g_symbols.worldPlayerInFocus, "CWorld::PlayerInFocus", false, handle, scan,
        {"_ZN6CWorld13PlayerInFocusE"},
        {"_ZN6CWorld13PlayerInFocusE"});

    resolveSymbol(g_symbols.findPlayerPed, "FindPlayerPed", true, handle, scan,
        {"_Z13FindPlayerPedv", "_Z13FindPlayerPedi"},
        {"_Z13FindPlayerPed"});

    resolveSymbol(g_symbols.findPlayerVehicle, "FindPlayerVehicle", true, handle, scan,
        {"_Z17FindPlayerVehiclev", "_Z17FindPlayerVehicleib", "_Z17FindPlayerVehiclei"},
        {"_Z17FindPlayerVehicle"});

    resolveSymbol(g_symbols.findPlayerCoors, "FindPlayerCoors", true, handle, scan,
        {"_Z15FindPlayerCoorsv"},
        {"_Z15FindPlayerCoors"});

    resolveSymbol(g_symbols.worldAdd, "CWorld::Add", true, handle, scan,
        {"_ZN6CWorld3AddEP7CEntity"},
        {"_ZN6CWorld3AddEP7CEntity"});

    // 3. Weapons & streaming
    resolveSymbol(g_symbols.pedGiveWeapon, "CPed::GiveWeapon", true, handle, scan,
        {"_ZN4CPed10GiveWeaponE11eWeaponTypejb", "_ZN4CPed10GiveWeaponE11eWeaponTypeib"},
        {"_ZN4CPed10GiveWeaponE"});

    resolveSymbol(g_symbols.pedSetAmmo, "CPed::SetAmmo", true, handle, scan,
        {"_ZN4CPed7SetAmmoE11eWeaponTypej", "_ZN4CPed7SetAmmoE11eWeaponTypei"},
        {"_ZN4CPed7SetAmmoE"});

    resolveSymbol(g_symbols.pedSetCurrentWeapon, "CPed::SetCurrentWeapon", true, handle, scan,
        {"_ZN4CPed16SetCurrentWeaponE11eWeaponType", "_ZN4CPed16SetCurrentWeaponEi"},
        {"_ZN4CPed16SetCurrentWeaponE"});

    resolveSymbol(g_symbols.pedClearWeapons, "CPed::ClearWeapons", true, handle, scan,
        {"_ZN4CPed12ClearWeaponsEv"},
        {"_ZN4CPed12ClearWeaponsE"});

    resolveSymbol(g_symbols.pedAddWeaponModel, "CPed::AddWeaponModel", true, handle, scan,
        {"_ZN4CPed14AddWeaponModelEi"},
        {"_ZN4CPed14AddWeaponModelE"});

    resolveSymbol(g_symbols.pedRemoveWeaponModel, "CPed::RemoveWeaponModel", true, handle, scan,
        {"_ZN4CPed17RemoveWeaponModelEi"},
        {"_ZN4CPed17RemoveWeaponModelE"});

    resolveSymbol(g_symbols.pedSetModelIndex, "CPed::SetModelIndex", true, handle, scan,
        {"_ZN4CPed13SetModelIndexEj", "_ZN10CPlayerPed13SetModelIndexEj"},
        {"_ZN4CPed13SetModelIndexE", "_ZN10CPlayerPed13SetModelIndexE"});

    resolveSymbol(g_symbols.pedDeleteRwObject, "CPed::DeleteRwObject", true, handle, scan,
        {"_ZN4CPed14DeleteRwObjectEv", "_ZN7CEntity14DeleteRwObjectEv"},
        {"_ZN4CPed14DeleteRwObjectE", "_ZN7CEntity14DeleteRwObjectE"});

    resolveSymbol(g_symbols.pedUndress, "CPed::Undress", true, handle, scan,
        {"_ZN4CPed7UndressEPKc", "_ZN10CPlayerPed7UndressEPKc"},
        {"_ZN4CPed7UndressE", "_ZN10CPlayerPed7UndressE"});

    resolveSymbol(g_symbols.pedDress, "CPed::Dress", true, handle, scan,
        {"_ZN4CPed5DressEv", "_ZN10CPlayerPed5DressEv"},
        {"_ZN4CPed5DressE", "_ZN10CPlayerPed5DressE"});

    resolveSymbol(g_symbols.changePlayerModel, "ChangePlayerModel", true, handle, scan,
        {"_Z17ChangePlayerModelPKc"},
        {"_Z17ChangePlayerModel"});

    resolveSymbol(g_symbols.getWeaponInfo, "CWeaponInfo::GetWeaponInfo", true, handle, scan,
        {"_ZN11CWeaponInfo13GetWeaponInfoE11eWeaponType"},
        {"_ZN11CWeaponInfo13GetWeaponInfoE"});

    resolveSymbol(g_symbols.cameraUseMouse3rdPerson, "CCamera::m_bUseMouse3rdPerson", false, handle, scan,
        {"_ZN7CCamera20m_bUseMouse3rdPersonE"},
        {"_ZN7CCamera20m_bUseMouse3rdPersonE"});

    resolveSymbol(g_symbols.modelInfoPtrs, "CModelInfo::ms_modelInfoPtrs", false, handle, scan,
        {"_ZN10CModelInfo16ms_modelInfoPtrsE"},
        {"_ZN10CModelInfo16ms_modelInfoPtrsE"});

    resolveSymbol(g_symbols.requestModel, "CStreaming::RequestModel", true, handle, scan,
        {"_ZN10CStreaming12RequestModelEii"},
        {"_ZN10CStreaming12RequestModelE"});

    resolveSymbol(g_symbols.requestSpecialModel, "CStreaming::RequestSpecialModel", true, handle, scan,
        {"_ZN10CStreaming19RequestSpecialModelEiPKci"},
        {"_ZN10CStreaming19RequestSpecialModelE"});

    resolveSymbol(g_symbols.loadAllRequestedModels, "CStreaming::LoadAllRequestedModels", true, handle, scan,
        {"_ZN10CStreaming22LoadAllRequestedModelsEb"},
        {"_ZN10CStreaming22LoadAllRequestedModelsE"});

    resolveSymbol(g_symbols.setModelIsDeletable, "CStreaming::SetModelIsDeletable", true, handle, scan,
        {"_ZN10CStreaming19SetModelIsDeletableEi"},
        {"_ZN10CStreaming19SetModelIsDeletableE"});

    resolveSymbol(g_symbols.extraObjectsDir, "CStreaming::ms_pExtraObjectsDir", false, handle, scan,
        {"_ZN10CStreaming19ms_pExtraObjectsDirE"},
        {"_ZN10CStreaming19ms_pExtraObjectsDirE"});

    resolveSymbol(g_symbols.directoryFindItem, "CDirectory::FindItem", true, handle, scan,
        {"_ZN10CDirectory8FindItemEPKcRjS2_"},
        {"_ZN10CDirectory8FindItemEPKc"});

    // 3b. Vehicle physics, flying, damage & input pad
    resolveSymbol(g_symbols.vehicleAllDodosCheat, "CVehicle::bAllDodosCheat", false, handle, scan,
        {"_ZN8CVehicle14bAllDodosCheatE"},
        {"_ZN8CVehicle14bAllDodosCheatE"});

    resolveSymbol(g_symbols.vehicleFlyingControl, "CVehicle::FlyingControl", true, handle, scan,
        {"_ZN8CVehicle13FlyingControlE12eFlightModel"},
        {"_ZN8CVehicle13FlyingControlE"});

    resolveSymbol(g_symbols.physicalApplyMoveForce, "CPhysical::ApplyMoveForce", true, handle, scan,
        {"_ZN9CPhysical14ApplyMoveForceEfff"},
        {"_ZN9CPhysical14ApplyMoveForceE"});

    resolveSymbol(g_symbols.damageResetStatus, "CDamageManager::ResetDamageStatus", true, handle, scan,
        {"_ZN14CDamageManager17ResetDamageStatusEv"},
        {"_ZN14CDamageManager17ResetDamageStatusE"});

    resolveSymbol(g_symbols.padGetPad, "CPad::GetPad", true, handle, scan,
        {"_ZN4CPad6GetPadEi"},
        {"_ZN4CPad6GetPadE"});

    resolveSymbol(g_symbols.padGetAccelerate, "CPad::GetAccelerate", true, handle, scan,
        {"_ZN4CPad13GetAccelerateEv"},
        {"_ZN4CPad13GetAccelerateE"});

    resolveSymbol(g_symbols.padGetBrake, "CPad::GetBrake", true, handle, scan,
        {"_ZN4CPad8GetBrakeEv"},
        {"_ZN4CPad8GetBrakeE"});

    resolveSymbol(g_symbols.padGetSteeringLR, "CPad::GetSteeringLeftRight", true, handle, scan,
        {"_ZN4CPad20GetSteeringLeftRightEv"},
        {"_ZN4CPad20GetSteeringLeftRightE"});

    resolveSymbol(g_symbols.padGetSteeringUD, "CPad::GetSteeringUpDown", true, handle, scan,
        {"_ZN4CPad17GetSteeringUpDownEv"},
        {"_ZN4CPad17GetSteeringUpDownE"});

    resolveSymbol(g_symbols.padGetHandBrake, "CPad::GetHandBrake", true, handle, scan,
        {"_ZN4CPad12GetHandBrakeEv"},
        {"_ZN4CPad12GetHandBrakeE"});

    // 4. Built-in GTA:VC v1.07 cheat functions (global C++ functions in libGTAVC.so)
    resolveSymbol(g_symbols.healthCheat, "HealthCheat", true, handle, scan,
        {"_Z11HealthCheath", "_Z11HealthCheatv"},
        {"_Z11HealthCheat"});

    resolveSymbol(g_symbols.armourCheat, "ArmourCheat", true, handle, scan,
        {"_Z11ArmourCheatv"},
        {"_Z11ArmourCheat"});

    resolveSymbol(g_symbols.weaponCheat1, "WeaponCheat1", true, handle, scan,
        {"_Z12WeaponCheat1v"},
        {"_Z12WeaponCheat1"});

    resolveSymbol(g_symbols.weaponCheat2, "WeaponCheat2", true, handle, scan,
        {"_Z12WeaponCheat2v"},
        {"_Z12WeaponCheat2"});

    resolveSymbol(g_symbols.weaponCheat3, "WeaponCheat3", true, handle, scan,
        {"_Z12WeaponCheat3v"},
        {"_Z12WeaponCheat3"});

    resolveSymbol(g_symbols.vehicleCheat, "VehicleCheat", true, handle, scan,
        {"_Z12VehicleCheati"},
        {"_Z12VehicleCheat"});

    resolveSymbol(g_symbols.tankCheat, "TankCheat", true, handle, scan,
        {"_Z9TankCheatv"},
        {"_Z9TankCheat"});

    resolveSymbol(g_symbols.wantedLevelUpCheat, "WantedLevelUpCheat", true, handle, scan,
        {"_Z18WantedLevelUpCheatv"},
        {"_Z18WantedLevelUpCheat"});

    resolveSymbol(g_symbols.wantedLevelDownCheat, "WantedLevelDownCheat", true, handle, scan,
        {"_Z20WantedLevelDownCheatv"},
        {"_Z20WantedLevelDownCheat"});

    resolveSymbol(g_symbols.sunnyWeatherCheat, "SunnyWeatherCheat", true, handle, scan,
        {"_Z17SunnyWeatherCheatv"},
        {"_Z17SunnyWeatherCheat"});

    resolveSymbol(g_symbols.rainyWeatherCheat, "RainyWeatherCheat", true, handle, scan,
        {"_Z17RainyWeatherCheatv"},
        {"_Z17RainyWeatherCheat"});

    resolveSymbol(g_symbols.foggyWeatherCheat, "FoggyWeatherCheat", true, handle, scan,
        {"_Z17FoggyWeatherCheatv"},
        {"_Z17FoggyWeatherCheat"});

    resolveSymbol(g_symbols.cloudyWeatherCheat, "CloudyWeatherCheat", true, handle, scan,
        {"_Z18CloudyWeatherCheatv"},
        {"_Z18CloudyWeatherCheat"});

    // 5. Wanted, Vehicle Fix, Weather direct helpers
    resolveSymbol(g_symbols.wantedCheatLevel, "CWanted::CheatWantedLevel", true, handle, scan,
        {"_ZN7CWanted16CheatWantedLevelEi"},
        {"_ZN7CWanted16CheatWantedLevelE"});

    resolveSymbol(g_symbols.wantedSetLevel, "CWanted::SetWantedLevel", true, handle, scan,
        {"_ZN7CWanted14SetWantedLevelEi"},
        {"_ZN7CWanted14SetWantedLevelE"});

    resolveSymbol(g_symbols.automobileFix, "CAutomobile::Fix", true, handle, scan,
        {"_ZN11CAutomobile3FixEv"},
        {"_ZN11CAutomobile3FixE"});

    resolveSymbol(g_symbols.bikeFix, "CBike::Fix", true, handle, scan,
        {"_ZN5CBike3FixEv"},
        {"_ZN5CBike3FixE"});

    resolveSymbol(g_symbols.forceWeatherNow, "CWeather::ForceWeatherNow", true, handle, scan,
        {"_ZN8CWeather15ForceWeatherNowEs"},
        {"_ZN8CWeather15ForceWeatherNowE"});

    // 6. Subtitle functions (exact v1.07 signatures first)
    resolveSymbol(g_symbols.messagesAddMessage, "CMessages::AddMessage", true, handle, scan,
        {
            "_ZN9CMessages10AddMessageEPtjt",
            "_ZN9CMessages10AddMessageEPKtjt",
            "_ZN9CMessages10AddMessageEPtjj",
            "_ZN9CMessages10AddMessageEPtjtbb",
            "_ZN9CMessages10AddMessageEPcjt",
            "_ZN9CMessages10AddMessageEPKcjt",
        },
        {"_ZN9CMessages10AddMessageE"},
        {"WithNumber", "WithString", "JumpQ", "Soon"});

    resolveSymbol(g_symbols.messagesAddMessageJumpQ, "CMessages::AddMessageJumpQ", true, handle, scan,
        {
            "_ZN9CMessages15AddMessageJumpQEPtjt",
            "_ZN9CMessages15AddMessageJumpQEPKtjt",
            "_ZN9CMessages15AddMessageJumpQEPtjj",
            "_ZN9CMessages15AddMessageJumpQEPtjtbb",
            "_ZN9CMessages15AddMessageJumpQEPcjt",
            "_ZN9CMessages15AddMessageJumpQEPKcjt",
        },
        {"_ZN9CMessages15AddMessageJumpQE"},
        {"WithNumber", "WithString"});

    resolveSymbol(g_symbols.messagesAddBigMessage, "CMessages::AddBigMessage", true, handle, scan,
        {
            "_ZN9CMessages13AddBigMessageEPtjt",
            "_ZN9CMessages13AddBigMessageEPKtjt",
            "_ZN9CMessages13AddBigMessageEPtjj",
            "_ZN9CMessages13AddBigMessageEPcjt",
            "_ZN9CMessages13AddBigMessageEPKcjt",
        },
        {"_ZN9CMessages13AddBigMessageE"},
        {"WithNumber", "Q"});

    resolveSymbol(g_symbols.hudSetMessage, "CHud::SetMessage", true, handle, scan,
        {
            "_ZN4CHud10SetMessageEPt",
            "_ZN4CHud10SetMessageEPKt",
            "_ZN4CHud10SetMessageEPc",
            "_ZN4CHud10SetMessageEPKc",
        },
        {"_ZN4CHud10SetMessageE"});

    resolveSymbol(g_symbols.hudSetHelpMessage, "CHud::SetHelpMessage", true, handle, scan,
        {
            "_ZN4CHud14SetHelpMessageEPtbbb",
            "_ZN4CHud14SetHelpMessageEPtbb",
            "_ZN4CHud14SetHelpMessageEPtbbbb",
            "_ZN4CHud14SetHelpMessageEPKtbbb",
            "_ZN4CHud14SetHelpMessageEPKcbbb",
        },
        {"_ZN4CHud14SetHelpMessageE"});

    // 7. Mission script state
    resolveSymbol(g_symbols.onAMissionFlag, "CTheScripts::OnAMissionFlag", false, handle, scan,
        {"_ZN11CTheScripts14OnAMissionFlagE"},
        {"_ZN11CTheScripts14OnAMissionFlagE"});

    resolveSymbol(g_symbols.scriptSpace, "CTheScripts::ScriptSpace", false, handle, scan,
        {"_ZN11CTheScripts11ScriptSpaceE"},
        {"_ZN11CTheScripts11ScriptSpaceE"});

    resolveSymbol(g_symbols.pActiveScripts, "CTheScripts::pActiveScripts", false, handle, scan,
        {"_ZN11CTheScripts14pActiveScriptsE"},
        {"_ZN11CTheScripts14pActiveScriptsE"});

    MyModLogStep("SYM_RESOLVED", "Symbol resolution finished; dumping v1.07 summary table");
    DumpGtAvcSymbolsLog();
    return true;
}

void DumpGtAvcSymbolsLog() {
    const GtAvcSymbolEntry* entries[] = {
        &g_symbols.gameProcess,
        &g_symbols.timerUpdate,
        &g_symbols.ms_fTimeScale,
        &g_symbols.ms_fTimeStep,
        &g_symbols.worldPlayers,
        &g_symbols.worldPlayerInFocus,
        &g_symbols.findPlayerPed,
        &g_symbols.findPlayerVehicle,
        &g_symbols.findPlayerCoors,
        &g_symbols.worldAdd,
        &g_symbols.pedGiveWeapon,
        &g_symbols.pedSetAmmo,
        &g_symbols.pedSetCurrentWeapon,
        &g_symbols.pedClearWeapons,
        &g_symbols.pedAddWeaponModel,
        &g_symbols.pedRemoveWeaponModel,
        &g_symbols.pedSetModelIndex,
        &g_symbols.pedDeleteRwObject,
        &g_symbols.pedUndress,
        &g_symbols.pedDress,
        &g_symbols.changePlayerModel,
        &g_symbols.getWeaponInfo,
        &g_symbols.cameraUseMouse3rdPerson,
        &g_symbols.modelInfoPtrs,
        &g_symbols.requestModel,
        &g_symbols.requestSpecialModel,
        &g_symbols.loadAllRequestedModels,
        &g_symbols.setModelIsDeletable,
        &g_symbols.extraObjectsDir,
        &g_symbols.directoryFindItem,
        &g_symbols.vehicleAllDodosCheat,
        &g_symbols.vehicleFlyingControl,
        &g_symbols.physicalApplyMoveForce,
        &g_symbols.damageResetStatus,
        &g_symbols.padGetPad,
        &g_symbols.padGetAccelerate,
        &g_symbols.padGetBrake,
        &g_symbols.padGetSteeringLR,
        &g_symbols.padGetSteeringUD,
        &g_symbols.padGetHandBrake,
        &g_symbols.healthCheat,
        &g_symbols.armourCheat,
        &g_symbols.weaponCheat1,
        &g_symbols.weaponCheat2,
        &g_symbols.weaponCheat3,
        &g_symbols.vehicleCheat,
        &g_symbols.tankCheat,
        &g_symbols.wantedLevelUpCheat,
        &g_symbols.wantedLevelDownCheat,
        &g_symbols.sunnyWeatherCheat,
        &g_symbols.rainyWeatherCheat,
        &g_symbols.foggyWeatherCheat,
        &g_symbols.cloudyWeatherCheat,
        &g_symbols.wantedCheatLevel,
        &g_symbols.wantedSetLevel,
        &g_symbols.automobileFix,
        &g_symbols.bikeFix,
        &g_symbols.forceWeatherNow,
        &g_symbols.messagesAddMessage,
        &g_symbols.messagesAddMessageJumpQ,
        &g_symbols.messagesAddBigMessage,
        &g_symbols.hudSetMessage,
        &g_symbols.hudSetHelpMessage,
        &g_symbols.onAMissionFlag,
        &g_symbols.scriptSpace,
        &g_symbols.pActiveScripts,
    };

    MyModLogRaw("------------------------------------------------------------");
    MyModLogRaw("=== libMyMod.so v1.07 Symbol & Hook Summary (base=0x%08x, dynsyms=%zu) ===",
                static_cast<unsigned>(g_symbols.baseAddress),
                g_symbols.totalDynSymsScanned);

    int foundCount = 0;
    for (const GtAvcSymbolEntry* e : entries) {
        if (e->address) ++foundCount;
        uintptr_t addr = reinterpret_cast<uintptr_t>(e->address);
        const char* isa = e->address ? ((addr & 1u) ? "Thumb" : "ARM") : "-";
        MyModLogRaw("[%-9s] %-30s | addr=0x%08x | off=0x%08x | sz=%4zu | %-5s | hook=%-3s | args=%d | sym=%s",
                    e->address ? "FOUND" : "NOT_FOUND",
                    e->logicalName,
                    static_cast<unsigned>(addr),
                    static_cast<unsigned>(e->offset),
                    e->symSize,
                    isa,
                    e->hooked ? "YES" : "NO",
                    e->sig.paramCount,
                    e->mangledName.empty() ? "-" : e->mangledName.c_str());
    }

    MyModLogRaw("Summary: %d / %zu symbols resolved.",
                foundCount, sizeof(entries) / sizeof(entries[0]));
    MyModLogRaw("=== Verified libGTAVC.so v1.07 Struct Byte Offsets ===");
    MyModLogRaw("  CPlayerInfo (sizeof=0x%x): m_pPed=+0x%x, m_nMoney=+0x%x, m_nDisplayMoney=+0x%x, m_nMaxHealth=+0x%x, m_nMaxArmour=+0x%x",
                static_cast<unsigned>(GtAvcOffsets::kPlayerInfoSize),
                static_cast<unsigned>(GtAvcOffsets::kPlayerInfoPed),
                static_cast<unsigned>(GtAvcOffsets::kPlayerInfoMoney),
                static_cast<unsigned>(GtAvcOffsets::kPlayerInfoDisplayMoney),
                static_cast<unsigned>(GtAvcOffsets::kPlayerInfoMaxHealth),
                static_cast<unsigned>(GtAvcOffsets::kPlayerInfoMaxArmour));
    MyModLogRaw("  CPed/CPlayerPed: m_pos=+0x%x, proofs=+0x%x(0x%02x)/+0x%x(0x%02x), m_fHealth=+0x%x, m_fArmour=+0x%x, m_pMyVehicle=+0x%x, m_bInVehicle=+0x%x",
                static_cast<unsigned>(GtAvcOffsets::kEntityPos),
                static_cast<unsigned>(GtAvcOffsets::kEntityFlags56),
                static_cast<unsigned>(GtAvcOffsets::kProofMask56),
                static_cast<unsigned>(GtAvcOffsets::kEntityFlags57),
                static_cast<unsigned>(GtAvcOffsets::kProofMask57),
                static_cast<unsigned>(GtAvcOffsets::kPedHealth),
                static_cast<unsigned>(GtAvcOffsets::kPedArmour),
                static_cast<unsigned>(GtAvcOffsets::kPedMyVehicle),
                static_cast<unsigned>(GtAvcOffsets::kPedInVehicle));
    MyModLogRaw("  CPed Weapons: m_aWeapons=+0x%x (count=%zu, stride=0x%x: type=+0x%x state=+0x%x clip=+0x%x total=+0x%x), curWep=+0x%x, m_pWanted=+0x%x(level=+0x%x)",
                static_cast<unsigned>(GtAvcOffsets::kPedWeaponsArray),
                GtAvcOffsets::kPedWeaponSlotCount,
                static_cast<unsigned>(GtAvcOffsets::kWeaponStructSize),
                static_cast<unsigned>(GtAvcOffsets::kWeaponType),
                static_cast<unsigned>(GtAvcOffsets::kWeaponState),
                static_cast<unsigned>(GtAvcOffsets::kWeaponAmmoInClip),
                static_cast<unsigned>(GtAvcOffsets::kWeaponTotalAmmo),
                static_cast<unsigned>(GtAvcOffsets::kPedCurrentWeapon),
                static_cast<unsigned>(GtAvcOffsets::kPlayerPedWanted),
                static_cast<unsigned>(GtAvcOffsets::kWantedLevel));
    MyModLogRaw("  CVehicle: m_fHealth=+0x%x, m_nVehicleClass=+0x%x, m_pHandlingData=+0x%x(accel=+0x%x,maxVel=+0x%x,flags=+0x%x)",
                static_cast<unsigned>(GtAvcOffsets::kVehicleHealth),
                static_cast<unsigned>(GtAvcOffsets::kVehicleClass),
                static_cast<unsigned>(GtAvcOffsets::kVehicleHandlingData),
                static_cast<unsigned>(GtAvcOffsets::kHandlingEngineAccel),
                static_cast<unsigned>(GtAvcOffsets::kHandlingMaxVelocity),
                static_cast<unsigned>(GtAvcOffsets::kHandlingFlags));
    MyModLogRaw("  CPhysical/CMatrix: right=+0x%x, forward(up)=+0x%x, up(at)=+0x%x, pos=+0x%x, m_vecMoveSpeed=+0x%x, m_vecTurnSpeed=+0x%x, m_fMass=+0x%x",
                static_cast<unsigned>(GtAvcOffsets::kEntityRight),
                static_cast<unsigned>(GtAvcOffsets::kEntityForward),
                static_cast<unsigned>(GtAvcOffsets::kEntityUp),
                static_cast<unsigned>(GtAvcOffsets::kEntityPos),
                static_cast<unsigned>(GtAvcOffsets::kPhysicalMoveSpeed),
                static_cast<unsigned>(GtAvcOffsets::kPhysicalTurnSpeed),
                static_cast<unsigned>(GtAvcOffsets::kPhysicalMass));
    MyModLogRaw("  CVehicle Controls/Flags: steer=+0x%x, gas=+0x%x, brake=+0x%x, flags1FD=+0x%x(handbrake=0x%02x), flags1FF=+0x%x(damaged=0x%02x,canDmg=0x%02x), flags201=+0x%x(tyreProof=0x%02x)",
                static_cast<unsigned>(GtAvcOffsets::kVehicleSteerAngle),
                static_cast<unsigned>(GtAvcOffsets::kVehicleGasPedal),
                static_cast<unsigned>(GtAvcOffsets::kVehicleBrakePedal),
                static_cast<unsigned>(GtAvcOffsets::kVehicleFlags1FD),
                static_cast<unsigned>(GtAvcOffsets::kVehicleHandbrakeBit),
                static_cast<unsigned>(GtAvcOffsets::kVehicleFlags1FF),
                static_cast<unsigned>(GtAvcOffsets::kVehicleIsDamagedBit),
                static_cast<unsigned>(GtAvcOffsets::kVehicleCanBeDamagedBit),
                static_cast<unsigned>(GtAvcOffsets::kVehicleFlags201),
                static_cast<unsigned>(GtAvcOffsets::kVehicleTyresDontBurstBit));
    MyModLogRaw("  CAutomobile/CDamageManager(+0x%x): eng=+0x%x, wheels=+0x%x[4], doors=+0x%x[6], lights=+0x%x, panels=+0x%x, contactWheels=+0x%x | CBike: wheels=+0x%x[2], lean=+0x%x",
                static_cast<unsigned>(GtAvcOffsets::kAutoDamageManager),
                static_cast<unsigned>(GtAvcOffsets::kDmgEngineStatus),
                static_cast<unsigned>(GtAvcOffsets::kDmgWheelStatus),
                static_cast<unsigned>(GtAvcOffsets::kDmgDoorStatus),
                static_cast<unsigned>(GtAvcOffsets::kDmgLightStatus),
                static_cast<unsigned>(GtAvcOffsets::kDmgPanelStatus),
                static_cast<unsigned>(GtAvcOffsets::kAutoNumContactWheels),
                static_cast<unsigned>(GtAvcOffsets::kBikeWheelStatus),
                static_cast<unsigned>(GtAvcOffsets::kBikeLeanInput));
    MyModLogRaw("  CPed Models/Outfits: modelIdx=+0x%x, m_pWeaponModel=+0x%x, m_animGroup=+0x%x, m_ePedState=+0x%x, minigunBarrel=+0x%x",
                static_cast<unsigned>(GtAvcOffsets::kEntityModelIndex),
                static_cast<unsigned>(GtAvcOffsets::kPedWeaponModel),
                static_cast<unsigned>(GtAvcOffsets::kPedAnimGroup),
                static_cast<unsigned>(GtAvcOffsets::kPedState),
                static_cast<unsigned>(GtAvcOffsets::kPlayerPedMinigunBarrel));
    MyModLogRaw("  CWeaponInfo (sizeof=0x%x, count=%zu): fireType=+0x%x, clip=+0x%x, m_nDamage=+0x%x, model1=+0x%x, model2=+0x%x, m_nFlags=+0x%x (CANAIM=0x%x, WITHARM=0x%x), slot=+0x%x",
                static_cast<unsigned>(GtAvcOffsets::kWeaponInfoSize),
                GtAvcOffsets::kMaxWeaponTypes,
                static_cast<unsigned>(GtAvcOffsets::kWeaponInfoFireType),
                static_cast<unsigned>(GtAvcOffsets::kWeaponInfoClipSize),
                static_cast<unsigned>(GtAvcOffsets::kWeaponInfoDamage),
                static_cast<unsigned>(GtAvcOffsets::kWeaponInfoModelId1),
                static_cast<unsigned>(GtAvcOffsets::kWeaponInfoModelId2),
                static_cast<unsigned>(GtAvcOffsets::kWeaponInfoFlags),
                static_cast<unsigned>(GtAvcOffsets::kWeaponFlagCanAim),
                static_cast<unsigned>(GtAvcOffsets::kWeaponFlagCanAimWithArm),
                static_cast<unsigned>(GtAvcOffsets::kWeaponInfoSlot));
    MyModLogRaw("  Verified eWeaponType IDs (ms_aWeaponNames 0x3a6d0c): Spas12=%d, RocketLauncher(3DoCa)=%d, FlameThrower=%d, M60=%d, Minigun=%d",
                GtAvcOffsets::kWeaponTypeSpas12,
                GtAvcOffsets::kWeaponTypeRocketLauncher,
                GtAvcOffsets::kWeaponTypeFlameThrower,
                GtAvcOffsets::kWeaponTypeM60,
                GtAvcOffsets::kWeaponTypeMinigun);
    MyModLogRaw("  Verified v1.07 Outfits (.rodata 0x32d6e4..0x32d734): player, player2, player3, player4, player5, player6, player7, player8, player9, play10, play11 (+ play12)");
    MyModLogRaw("  Verified v1.07 Special Characters (.rodata 0x32a34c..0x32a394): igbuddy, igcandy, igken, ighlary, igjezz, igphil, igsonny, igmerc, igdick, igdiaz");
    MyModLogRaw("------------------------------------------------------------");
}
