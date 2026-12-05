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
    if (!info || !info->dlpi_name || !endsWith(info->dlpi_name, kTargetLib)) {
        return 0;
    }

    ctx->found = true;
    ctx->baseAddr = static_cast<uintptr_t>(info->dlpi_addr);
    ctx->loadedPath = info->dlpi_name;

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

    // 1. Try exact dlsym candidates first (fastest & most precise)
    if (dlHandle) {
        for (const char* cand : exactCandidates) {
            void* addr = dlsym(dlHandle, cand);
            if (addr) {
                const DynSymRecord* rec = findDynSymByName(scan, cand);
                if (expectFunction && rec && rec->symType != STT_NOTYPE && rec->symType != STT_FUNC) {
                    continue;
                }
                out.address = addr;
                out.mangledName = cand;
                if (rec) {
                    out.offset = rec->offset;
                    out.symSize = rec->symSize;
                    out.symType = rec->symType;
                } else if (scan.baseAddr && reinterpret_cast<uintptr_t>(addr) >= scan.baseAddr) {
                    out.offset = reinterpret_cast<uintptr_t>(addr) - scan.baseAddr;
                }
                if (expectFunction) {
                    out.sig = ParseMangledSignature(out.mangledName);
                }
                return true;
            }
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

// Skips an Itanium C++ ABI nested name or source-name component starting at pos.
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
        // Data symbol (no parameter list)
        return info;
    }

    info.rawSuffix = mangledName.substr(pos);

    // Zero-argument function: suffix == "v"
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
            // Pointer type (always 32-bit word in ARM32 AAPCS)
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

            // Consume pointee encoding
            if (pointee == 'P') {
                // Pointer to pointer: consume nested pointers + base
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
                // Builtin scalar pointee (t, c, w, v, i, j, etc.)
                ++i;
            }

            prevWasPtr.push_back(true);
            ++count;
            continue;
        }

        // 32-bit or smaller scalar integer/bool types in ARM32 AAPCS
        if (c == 'b' || c == 'c' || c == 'a' || c == 'h' ||
            c == 's' || c == 't' || c == 'i' || c == 'j' ||
            c == 'l' || c == 'm' || c == 'w') {
            ++i;
            prevWasPtr.push_back(false);
            ++count;
            continue;
        }

        // Substitution (S_, S0_, S1_, ...) - commonly repeats an earlier pointer type like Pt/PKt
        if (c == 'S') {
            ++i;
            size_t subIdx = 0;
            bool hasDigits = false;
            while (i < mangledName.size() && mangledName[i] != '_') {
                hasDigits = true;
                if (std::isdigit(static_cast<unsigned char>(mangledName[i]))) {
                    subIdx = subIdx * 36 + static_cast<size_t>(mangledName[i] - '0');
                }
                ++i;
            }
            if (i >= mangledName.size() || mangledName[i] != '_') {
                allScalar = false;
                break;
            }
            ++i; // consume '_'
            // Conservative: only accept substitution if previous params were pointers (32-bit)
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

        // Float/double/64-bit/struct-by-value/reference -> NOT simple 32-bit integer AAPCS!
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
        MyModLogStep("SYM_TIMEOUT", "Timed out waiting for %s", kTargetLib);
        return false;
    }

    g_symbols.baseAddress = scan.baseAddr;
    g_symbols.dlHandle = handle;
    g_symbols.totalDynSymsScanned = scan.symbols.size();
    MyModSetTargetLibBase(scan.baseAddr);
    g_gtavcLoaded.store(true, std::memory_order_release);

    MyModLogStep("LIB_FOUND", "Found %s path=%s base=0x%08x dynsyms=%zu",
                 kTargetLib,
                 scan.loadedPath.c_str(),
                 static_cast<unsigned>(scan.baseAddr),
                 scan.symbols.size());

    // Log all candidate CMessages/CHud/CGame symbols actually exported by this libGTAVC.so build
    // (critical for diagnosing v1.07 vs v1.09 vs v1.12 ABI differences)
    MyModLogRaw("--- Exported CMessages / CHud / CGame::Process candidates in libGTAVC.so ---");
    int dumpCount = 0;
    for (const auto& rec : scan.symbols) {
        if (startsWith(rec.name, "_ZN9CMessages10AddMessage") ||
            startsWith(rec.name, "_ZN9CMessages15AddMessageJumpQ") ||
            startsWith(rec.name, "_ZN9CMessages13AddBigMessage") ||
            startsWith(rec.name, "_ZN4CHud10SetMessage") ||
            startsWith(rec.name, "_ZN4CHud14SetHelpMessage") ||
            startsWith(rec.name, "_ZN5CGame7Process") ||
            startsWith(rec.name, "_ZN6CTimer6Update")) {
            MyModLogRaw("  CAND: %s | addr=0x%08x | off=0x%08x | sz=%zu | type=%u | isa=%s",
                        rec.name.c_str(),
                        static_cast<unsigned>(reinterpret_cast<uintptr_t>(rec.address)),
                        static_cast<unsigned>(rec.offset),
                        rec.symSize,
                        static_cast<unsigned>(rec.symType),
                        (reinterpret_cast<uintptr_t>(rec.address) & 1u) ? "Thumb" : "ARM");
            if (++dumpCount >= 40) break;
        }
    }

    // Resolve all required symbols
    resolveSymbol(g_symbols.ms_fTimeScale, "CTimer::ms_fTimeScale", false, handle, scan,
        {"_ZN6CTimer13ms_fTimeScaleE"},
        {"_ZN6CTimer13ms_fTimeScaleE"});

    resolveSymbol(g_symbols.worldPlayers, "CWorld::Players", false, handle, scan,
        {"_ZN6CWorld7PlayersE"},
        {"_ZN6CWorld7PlayersE"});

    resolveSymbol(g_symbols.findPlayerPed, "FindPlayerPed", true, handle, scan,
        {"_Z13FindPlayerPedv", "_Z13FindPlayerPedi"},
        {"_Z13FindPlayerPed"});

    resolveSymbol(g_symbols.findPlayerVehicle, "FindPlayerVehicle", true, handle, scan,
        {"_Z17FindPlayerVehiclev", "_Z17FindPlayerVehicleib", "_Z17FindPlayerVehiclei"},
        {"_Z17FindPlayerVehicle"});

    resolveSymbol(g_symbols.pedGiveWeapon, "CPed::GiveWeapon", true, handle, scan,
        {"_ZN4CPed10GiveWeaponE11eWeaponTypejb", "_ZN4CPed10GiveWeaponE11eWeaponTypeib"},
        {"_ZN4CPed10GiveWeaponE"});

    resolveSymbol(g_symbols.pedSetCurrentWeapon, "CPed::SetCurrentWeapon", true, handle, scan,
        {"_ZN4CPed16SetCurrentWeaponE11eWeaponType", "_ZN4CPed16SetCurrentWeaponEi"},
        {"_ZN4CPed16SetCurrentWeaponE"});

    resolveSymbol(g_symbols.requestModel, "CStreaming::RequestModel", true, handle, scan,
        {"_ZN10CStreaming12RequestModelEii"},
        {"_ZN10CStreaming12RequestModelE"});

    resolveSymbol(g_symbols.loadAllRequestedModels, "CStreaming::LoadAllRequestedModels", true, handle, scan,
        {"_ZN10CStreaming22LoadAllRequestedModelsEb"},
        {"_ZN10CStreaming22LoadAllRequestedModelsE"});

    resolveSymbol(g_symbols.createCarForScript, "CCarCtrl::CreateCarForScript", true, handle, scan,
        {"_ZN8CCarCtrl18CreateCarForScriptEi7CVectorh", "_ZN8CCarCtrl18CreateCarForScriptEi7CVectorb"},
        {"_ZN8CCarCtrl18CreateCarForScriptE"});

    resolveSymbol(g_symbols.worldAdd, "CWorld::Add", true, handle, scan,
        {"_ZN6CWorld3AddEP7CEntity"},
        {"_ZN6CWorld3AddEP7CEntity"});

    // Subtitle functions (supporting UCS-2 Pt/PKt and ASCII/UTF-8 Pc/PKc + 1..5 args across v1.07-v1.12)
    resolveSymbol(g_symbols.messagesAddMessage, "CMessages::AddMessage", true, handle, scan,
        {
            "_ZN9CMessages10AddMessageEPtjt",
            "_ZN9CMessages10AddMessageEPKtjt",
            "_ZN9CMessages10AddMessageEPtjj",
            "_ZN9CMessages10AddMessageEPtjtbb",
            "_ZN9CMessages10AddMessageEPKtjtbb",
            "_ZN9CMessages10AddMessageEPtjtb",
            "_ZN9CMessages10AddMessageEPcjt",
            "_ZN9CMessages10AddMessageEPKcjt",
            "_ZN9CMessages10AddMessageEPcjtbb",
            "_ZN9CMessages10AddMessageEPKcjtbb",
        },
        {"_ZN9CMessages10AddMessageE"},
        {"WithNumber", "WithString", "JumpQ", "Soon"});

    resolveSymbol(g_symbols.messagesAddMessageJumpQ, "CMessages::AddMessageJumpQ", true, handle, scan,
        {
            "_ZN9CMessages15AddMessageJumpQEPtjt",
            "_ZN9CMessages15AddMessageJumpQEPKtjt",
            "_ZN9CMessages15AddMessageJumpQEPtjj",
            "_ZN9CMessages15AddMessageJumpQEPtjtbb",
            "_ZN9CMessages15AddMessageJumpQEPKtjtbb",
            "_ZN9CMessages15AddMessageJumpQEPtjtb",
            "_ZN9CMessages15AddMessageJumpQEPcjt",
            "_ZN9CMessages15AddMessageJumpQEPKcjt",
            "_ZN9CMessages15AddMessageJumpQEPcjtbb",
            "_ZN9CMessages15AddMessageJumpQEPKcjtbb",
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
            "_ZN4CHud14SetHelpMessageEPtbb",
            "_ZN4CHud14SetHelpMessageEPtbbb",
            "_ZN4CHud14SetHelpMessageEPtbbbb",
            "_ZN4CHud14SetHelpMessageEPKtbb",
            "_ZN4CHud14SetHelpMessageEPKtbbb",
            "_ZN4CHud14SetHelpMessageEPKtbbbb",
            "_ZN4CHud14SetHelpMessageEPKcbb",
            "_ZN4CHud14SetHelpMessageEPKcbbb",
            "_ZN4CHud14SetHelpMessageEPKcbbbb",
            "_ZN4CHud14SetHelpMessageEPcbb",
            "_ZN4CHud14SetHelpMessageEPcbbb",
        },
        {"_ZN4CHud14SetHelpMessageE"});

    // Game loop & mission script state
    resolveSymbol(g_symbols.gameProcess, "CGame::Process", true, handle, scan,
        {"_ZN5CGame7ProcessEv"},
        {"_ZN5CGame7ProcessEv"});

    resolveSymbol(g_symbols.timerUpdate, "CTimer::Update", true, handle, scan,
        {"_ZN6CTimer6UpdateEv"},
        {"_ZN6CTimer6UpdateEv"});

    resolveSymbol(g_symbols.onAMissionFlag, "CTheScripts::OnAMissionFlag", false, handle, scan,
        {"_ZN11CTheScripts14OnAMissionFlagE"},
        {"_ZN11CTheScripts14OnAMissionFlagE"});

    resolveSymbol(g_symbols.scriptSpace, "CTheScripts::ScriptSpace", false, handle, scan,
        {"_ZN11CTheScripts11ScriptSpaceE"},
        {"_ZN11CTheScripts11ScriptSpaceE"});

    resolveSymbol(g_symbols.pActiveScripts, "CTheScripts::pActiveScripts", false, handle, scan,
        {"_ZN11CTheScripts14pActiveScriptsE"},
        {"_ZN11CTheScripts14pActiveScriptsE"});

    MyModLogStep("SYM_RESOLVED", "Symbol resolution finished; dumping summary table");
    DumpGtAvcSymbolsLog();
    return true;
}

void DumpGtAvcSymbolsLog() {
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

    MyModLogRaw("------------------------------------------------------------");
    MyModLogRaw("=== libMyMod.so Symbol & Hook Summary (base=0x%08x, dynsyms=%zu) ===",
                static_cast<unsigned>(g_symbols.baseAddress),
                g_symbols.totalDynSymsScanned);

    int foundCount = 0;
    for (const GtAvcSymbolEntry* e : entries) {
        if (e->address) ++foundCount;
        uintptr_t addr = reinterpret_cast<uintptr_t>(e->address);
        const char* isa = e->address ? ((addr & 1u) ? "Thumb" : "ARM") : "-";
        MyModLogRaw("[%-9s] %-30s | addr=0x%08x | off=0x%08x | sz=%4zu | %-5s | hook=%-3s | args=%d(%s) | sym=%s",
                    e->address ? "FOUND" : "NOT_FOUND",
                    e->logicalName,
                    static_cast<unsigned>(addr),
                    static_cast<unsigned>(e->offset),
                    e->symSize,
                    isa,
                    e->hooked ? "YES" : "NO",
                    e->sig.paramCount,
                    e->sig.valid ? (e->sig.allScalarOrPtr ? "OK" : "NONSCALAR") : "-",
                    e->mangledName.empty() ? "-" : e->mangledName.c_str());
    }

    MyModLogRaw("Summary: %d / %zu symbols resolved.",
                foundCount, sizeof(entries) / sizeof(entries[0]));
    MyModLogRaw("------------------------------------------------------------");
}
