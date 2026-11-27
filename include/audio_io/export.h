// export.h - DLL export/import macros
// Part of audio-io-1.0.0
// Professional cross-platform export pattern (like Qt, Boost, etc.)

#pragma once

// Platform detection
#if defined(_WIN32) || defined(_WIN64)
    #define AUDIO_IO_PLATFORM_WINDOWS
#elif defined(__linux__)
    #define AUDIO_IO_PLATFORM_LINUX
#elif defined(__APPLE__)
    #define AUDIO_IO_PLATFORM_MACOS
#else
    #define AUDIO_IO_PLATFORM_UNIX
#endif

// Export/Import macros
#ifdef AUDIO_IO_PLATFORM_WINDOWS
    #ifdef AUDIO_IO_BUILDING_DLL
        // Building the DLL - export symbols
        #define AUDIO_IO_API __declspec(dllexport)
    #else
        // Using the DLL - import symbols
        #define AUDIO_IO_API __declspec(dllimport)
    #endif
#else
    // Linux/macOS/Unix: No special export needed for static library
    // If building shared library in the future, use: __attribute__((visibility("default")))
    #define AUDIO_IO_API
#endif

// Disable warning about DLL interface for STL types (Windows only)
#ifdef _MSC_VER
    #pragma warning(push)
    #pragma warning(disable: 4251)  // class needs to have dll-interface
    #pragma warning(disable: 4275)  // non dll-interface class used as base
#endif
