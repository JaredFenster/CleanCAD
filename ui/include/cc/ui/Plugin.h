#pragma once

// A C++ plugin for CleanCAD: a DLL or shared library in the add-ins folder, built against nothing but this header. It is
// plain C across the boundary, so a plugin keeps working through compiler and library changes as long as the version does.
//
//   #include "cc/ui/Plugin.h"
//   static void hello(void* user) { auto* host = static_cast<CleanCADHost*>(user); host->status(host->context, "Hello"); }
//   CC_PLUGIN_API int cleancad_plugin_version() { return CLEANCAD_PLUGIN_VERSION; }
//   CC_PLUGIN_API void cleancad_plugin_start(CleanCADHost* host) {
//       host->add_command(host->context, "hello", "Say Hello", "scripts", hello, host);
//   }
//   CC_PLUGIN_API void cleancad_plugin_stop(CleanCADHost* host) {}   // optional
//
// Everything a plugin does to a design is an op, as everywhere (cc/doc/Document.h): undoable, journaled.

#define CLEANCAD_PLUGIN_VERSION 1

#ifdef _WIN32
#define CC_PLUGIN_API extern "C" __declspec(dllexport)
#else
#define CC_PLUGIN_API extern "C" __attribute__((visibility("default")))
#endif

extern "C" {

struct CleanCADHost {
    int version;     // CLEANCAD_PLUGIN_VERSION
    void* context;   // pass it back to each call

    // A command on the Utilities tab, under Add-ins; also found by the S key. `run` gets `user`.
    void (*add_command)(void* context, const char* id, const char* label, const char* icon, void (*run)(void* user), void* user);
    // A line in the status bar.
    void (*status)(void* context, const char* message);
    // An op on the design in the window: its result as JSON. On failure *ok is 0 and the result is the reason. The text
    // lasts until the next call.
    const char* (*apply)(void* context, const char* op, const char* json_args, int* ok);
    // The design in the window, as Python's d.info() gives it. The text lasts until the next call.
    const char* (*info)(void* context);
};
}
