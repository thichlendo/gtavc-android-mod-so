#pragma once

#include <cstddef>
#include <cstdint>
#include <string>

struct CVector {
    float x;
    float y;
    float z;
};

enum class TextParamEncoding {
    Unknown = 0,
    Ucs2,   // unsigned short* / const unsigned short* (Pt / PKt)
    Utf8,   // char* / const char* (Pc / PKc)
    Wide32, // wchar_t* / const wchar_t* on ARM32 (Pw / PKw)
};

struct MangledSignatureInfo {
    bool valid = false;
    int paramCount = 0;
    TextParamEncoding firstParamText = TextParamEncoding::Unknown;
    bool allScalarOrPtr = false;
    std::string rawSuffix;
};

struct GtAvcSymbolEntry {
    const char* logicalName = "";
    std::string mangledName;
    void* address = nullptr;
    uintptr_t offset = 0;
    size_t symSize = 0;
    uint8_t symType = 0;
    bool hooked = false;
    MangledSignatureInfo sig;
};

struct GtAvcSymbols {
    uintptr_t baseAddress = 0;
    void* dlHandle = nullptr;
    size_t totalDynSymsScanned = 0;

    // Core targets
    GtAvcSymbolEntry ms_fTimeScale;          // CTimer::ms_fTimeScale
    GtAvcSymbolEntry worldPlayers;           // CWorld::Players
    GtAvcSymbolEntry findPlayerPed;          // FindPlayerPed
    GtAvcSymbolEntry findPlayerVehicle;      // FindPlayerVehicle
    GtAvcSymbolEntry pedGiveWeapon;          // CPed::GiveWeapon
    GtAvcSymbolEntry pedSetCurrentWeapon;    // CPed::SetCurrentWeapon
    GtAvcSymbolEntry requestModel;           // CStreaming::RequestModel
    GtAvcSymbolEntry loadAllRequestedModels; // CStreaming::LoadAllRequestedModels
    GtAvcSymbolEntry createCarForScript;     // CCarCtrl::CreateCarForScript
    GtAvcSymbolEntry worldAdd;               // CWorld::Add

    // Subtitle targets (hooked ONLY to read text, never touching CFont)
    GtAvcSymbolEntry messagesAddMessage;      // CMessages::AddMessage
    GtAvcSymbolEntry messagesAddMessageJumpQ; // CMessages::AddMessageJumpQ
    GtAvcSymbolEntry messagesAddBigMessage;   // CMessages::AddBigMessage
    GtAvcSymbolEntry hudSetMessage;           // CHud::SetMessage
    GtAvcSymbolEntry hudSetHelpMessage;       // CHud::SetHelpMessage

    // Game loop & mission helpers
    GtAvcSymbolEntry gameProcess;    // CGame::Process
    GtAvcSymbolEntry timerUpdate;    // CTimer::Update
    GtAvcSymbolEntry onAMissionFlag; // CTheScripts::OnAMissionFlag
    GtAvcSymbolEntry scriptSpace;    // CTheScripts::ScriptSpace
    GtAvcSymbolEntry pActiveScripts; // CTheScripts::pActiveScripts
};

extern GtAvcSymbols g_symbols;

// Decodes an Itanium C++ ABI mangled function symbol's parameter list for ARM32 AAPCS validation.
MangledSignatureInfo ParseMangledSignature(const std::string& mangledName);

const char* TextEncodingName(TextParamEncoding enc);

// Returns true once libGTAVC.so has been located in the process.
bool IsGtAvcLibLoaded();

// Waits until libGTAVC.so is loaded into the process, scans its ELF .dynsym table
// combined with dlsym, populates g_symbols, and logs detailed step-by-step reports.
bool InitGtAvcSymbols();

// Appends the full resolved symbol & hook status summary to mymod_symbols.log.
void DumpGtAvcSymbolsLog();
