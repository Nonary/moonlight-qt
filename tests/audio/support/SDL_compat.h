#pragma once

// Synchronous SDL boundary for replaying queue reads, writes and device pulls.
#include <algorithm>
#include <cassert>
#include <cstdint>
#include <cstdlib>

using Uint32 = uint32_t;
using Uint64 = uint64_t;
using SDL_AudioDeviceID = Uint32;
struct SDL_AudioSpec {
    int freq, format, channels, samples, size;
};
struct SDL_Thread {
    int (*run)(void*);
    void* context;
};

#define SDLCALL
#define SDL_zero(x) ((x) = {})
#define SDL_arraysize(x) (sizeof(x) / sizeof((x)[0]))
#define SDL_assert assert
#define SDL_malloc std::malloc
#define SDL_calloc std::calloc
#define SDL_free std::free
#define SDL_atoi std::atoi
#define SDL_clamp std::clamp
#define SDL_min std::min
#define SDL_max std::max
constexpr int SDL_INIT_AUDIO = 1;
constexpr int SDL_AUDIO_STOPPED = 0;
constexpr int AUDIO_F32SYS = 1;
constexpr int SDL_LOG_CATEGORY_APPLICATION = 0;

inline int SDL_WasInit(int) { return 0; }
inline int SDL_InitSubSystem(int) { return 0; }
inline void SDL_QuitSubSystem(int) {}
inline SDL_AudioDeviceID SDL_OpenAudioDevice(const char*, int, SDL_AudioSpec* want, SDL_AudioSpec* have, int) {
    *have = *want;
    return 1;
}
inline void SDL_CloseAudioDevice(SDL_AudioDeviceID) {}
inline void SDL_PauseAudioDevice(SDL_AudioDeviceID, int) {}
inline const char* SDL_GetError() { return ""; }
inline const char* SDL_GetCurrentAudioDriver() { return "simulation"; }
inline void SDL_LogError(int, const char*, ...) { std::abort(); }
inline Uint64 SDL_GetPerformanceFrequency() { return 1000000; }
inline void SDL_WaitThread(SDL_Thread*, int*) {}

void SDL_LogInfo(int, const char*, ...);
const char* SDL_getenv(const char* name);
SDL_Thread* SDL_CreateThread(int (*run)(void*), const char*, void* context);
void SDL_Delay(Uint32 ms);
Uint64 SDL_GetPerformanceCounter();
int SDL_GetAudioDeviceStatus(SDL_AudioDeviceID);
Uint32 SDL_GetQueuedAudioSize(SDL_AudioDeviceID);
int SDL_QueueAudio(SDL_AudioDeviceID, const void* data, Uint32 bytes);
