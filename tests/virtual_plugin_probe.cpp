#define WIN32_LEAN_AND_MEAN
#include <windows.h>

static volatile int g_f4seStarted = 0;

extern "C" __declspec(dllexport) int StratumPluginPing() {
    return 0x572A70;
}

extern "C" __declspec(dllexport) void StartF4SE() {
    g_f4seStarted = 1;
}

extern "C" __declspec(dllexport) int StratumF4seWasStarted() {
    return g_f4seStarted;
}

BOOL WINAPI DllMain(HINSTANCE, DWORD, LPVOID) {
    return TRUE;
}
