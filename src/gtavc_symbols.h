#pragma once

#include <cstdint>
#include <string>

struct CVector {
    float x;
    float y;
    float z;
};

struct GtAvcSymbolEntry {
    const char* logicalName = "";
    std::string mangledName;
    void* address = nullptr;
    uintptr_t offset = 0;
    bool hooked = false;
};

struct GtAvcSymbols {
    uintptr_t baseAddress = 0;
    void* dlHandle = nullptr;
    size_t totalDynSymsScanned = 0;

    // Core targets
    GtAvcSymbolEntry ms_fTimeScale;         // CTimer::ms_fTimeScale
    GtAvcSymbolEntry worldPlayers;          // CWorld::Players
    GtAvcSymbolEntry findPlayerPed;         // FindPlayerPed
    GtAvcSymbolEntry findPlayerVehicle;     // FindPlayerVehicle
    GtAvcSymbolEntry pedGiveWeapon;         // CPed::GiveWeapon
    GtAvcSymbolEntry pedSetCurrentWeapon;   // CPed::SetCurrentWeapon
    GtAvcSymbolEntry requestModel;          // CStreaming::RequestModel
    GtAvcSymbolEntry loadAllRequestedModels;// CStreaming::LoadAllRequestedModels
    GtAvcSymbolEntry createCarForScript;    // CCarCtrl::CreateCarForScript
    GtAvcSymbolEntry worldAdd;              // CWorld::Add

    // Subtitle targets (hooked ONLY to read text, never touching CFont)
    GtAvcSymbolEntry messagesAddMessage;      // CMessages::AddMessage
    GtAvcSymbolEntry messagesAddMessageJumpQ; // CMessages::AddMessageJumpQ
    GtAvcSymbolEntry messagesAddBigMessage;   // CMessages::AddBigMessage
    GtAvcSymbolEntry hudSetMessage;           // CHud::SetMessage
    GtAvcSymbolEntry hudSetHelpMessage;       // CHud::SetHelpMessage

    // Game loop & mission helpers
    GtAvcSymbolEntry gameProcess;           // CGame::Process
    GtAvcSymbolEntry timerUpdate;           // CTimer::Update
    GtAvcSymbolEntry onAMissionFlag;        // CTheScripts::OnAMissionFlag
    GtAvcSymbolEntry scriptSpace;           // CTheScripts::ScriptSpace
    GtAvcSymbolEntry pActiveScripts;        // CTheScripts::pActiveScripts
};

extern GtAvcSymbols g_symbols;

// Waits until libGTAVC.so is loaded into the process, scans its ELF .dynsym table
// combined with dlsym, populates g_symbols, and writes the report log.
bool InitGtAvcSymbols();

// Writes/updates /storage/emulated/0/Android/data/com.rockstargames.gtavc/files/mymod_symbols.log
void DumpGtAvcSymbolsLog();
