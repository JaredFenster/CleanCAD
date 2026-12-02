#pragma once

// What the running app offers Python (cleancad.app). The app fills these in before starting
// Python; headless, they stay empty and cleancad.app raises "no CleanCAD window".

#include "cc/doc/Document.h"

#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace cc::py {

struct AppHooks {
    // On the window's thread, perform a view-dependent hook against the entry's pinned document. Refuses a background
    // document, never steals the user's tab. A deliberate scripted tab switch updates the pin before the call ends.
    std::function<void(const std::function<void()>&)> documentViewCall;
    // The REPL connection's document survives between entries, independently of the user's active tab. No reservation
    // until the entry accesses it. bind=false just reads the pin; bind=true restores it (null: a new connection).
    std::function<std::shared_ptr<cc::doc::Document>(std::shared_ptr<cc::doc::Document>, bool bind)> documentContext;
    std::function<std::shared_ptr<cc::doc::Document>()> activeDocument;
    // Find the current target (or a named open document) without reserving it, retargeting the REPL or touching the view.
    std::function<std::shared_ptr<cc::doc::Document>(const std::string& name)> inspectDocument;
    std::function<void(std::shared_ptr<cc::doc::Document>)> showDocument;
    std::function<std::string(const std::string& path, int width, int height)> screenshot;   // returns the path
    // Several views in one call (JSON [{"path", "view"?, "zoom"?, "yaw"?, "pitch"?}]): the result waited for once, each view
    // set at once and grabbed, the camera put back after. Returns the paths (JSON).
    std::function<std::string(const std::string& spec)> screenshots;
    std::function<void()> fit;
    std::function<std::string()> resetGraphics;   // the view's graphics device started again: {"ok", "restarts"} (JSON)
    std::function<void(int ms)> wait;   // runs the app (frames, timers, background work) that long
    std::function<bool(const std::string& name, double zoom)> view;   // standard view + zoom
    std::function<void(const std::string&)> status;   // a message in the status bar
    // "light" | "dark" | {"mode", "body", "accent", "usage"} as JSON | "" (just ask); returns the current one as JSON.
    std::function<std::string(const std::string&)> theme;
    std::function<std::string()> pendingCommands;
    std::function<void(const std::string&, const std::string&, const std::string&, const std::string&, const std::string&)> addCommand;
    std::function<void(const std::string&)> removeCommand;
    std::function<void(const std::string&)> addinForm;
    std::function<void(const std::string&)> loadPlugin;
    std::function<bool(const std::string&)> pluginLoaded;
    std::function<std::string()> dataDir;
    std::function<std::string()> autostartAddins;
    std::function<std::string(const std::string&, double, double)> imagePixel;
    std::function<std::string()> notifications;
    std::function<void(const std::string&)> nextFolder;
    std::function<std::vector<std::shared_ptr<cc::doc::Document>>()> documents;   // one a tab
    // Closes its tab. answer, if it's modified: "save" | "discard" | "cancel"; "": ask. False: it stayed.
    std::function<bool(std::shared_ptr<cc::doc::Document>, const std::string& answer)> closeDocument;
    std::function<void(const std::string&)> nextAnswer;   // what the next question a script can't click answers
    std::function<void(const std::string&)> preferences;   // opens Preferences at a tab
    std::function<void(const std::string&)> nextFile;      // what the next file dialog answers, unopened
    std::function<void()> quit;                       // thread-safe: asks the app to quit
    // The browser's eyes: a key ("sketch:<id>", "origin:XY", "folder:<id>", "bodies", ...);
    // show 1 / hide 0 / -1 just ask. Returns whether it is shown now.
    std::function<bool(const std::string& key, int show)> visibility;
    // Runs a toolbar command by its id (its name, lower case, "_" between words); false if none.
    std::function<bool(const std::string& id)> command;
    std::function<std::string()> selection;           // JSON list of what the user has selected
    std::function<void(const std::string&)> select;   // replaces the selection (same JSON shape)
    std::function<std::string(double x, double y)> pick;   // what is under a window point (logical px), JSON
    // Everything under a window point, in the view's order (mode "all"), or Select Other's list there ("other"), or what a
    // click would take ("candidate"): JSON.
    std::function<std::string(double x, double y, const std::string& mode)> pickList;
    std::function<std::string()> hover;                     // what the view shows hovered: JSON
    // Sketch mode and input, as a user would give it.
    std::function<void(const std::string& sketch)> editSketch;        // "" = finish
    std::function<void(const std::string& tool)> sketchTool;
    std::function<void(const std::string& action, double x, double y, const std::string& button,
                       const std::string& modifiers)> mouse;           // press | move | release | click | double
    std::function<void(const std::string& key)> key;
    // Input delivered later from the event loop, as a user's would come while a script's call waits (tests of the busy
    // window): a JSON list of {"at" ms, "kind": wheel | press | release | move | double | key, "x", "y", "button",
    // "buttons", "delta", "key", "widget" (a named widget instead of the 3D view)}; kind "read": that widget's text then,
    // "state": ui_state() then, kept for the next call, which returns them (JSON [{"at", "kind", "widget", "text"}]).
    std::function<std::string(const std::string& events)> postInput;
    // Input to a named widget of the window ("timeline", "browser"): action as mouse's, or "key"
    // (button = the key's name); x, y logical pixels in it.
    std::function<void(const std::string& widget, const std::string& action, double x, double y,
                       const std::string& button, const std::string& modifiers)> widgetInput;
    std::function<std::string(double x, double y, double z)> project;  // JSON [x, y] (logical px) or null
    std::function<void(const std::string&)> saveView;
    std::function<std::string()> viewSize;                              // JSON [width, height] (logical px)
    // The view's camera: "orthographic" | "perspective" set (as the Display menu's Camera does, remembered); "" leaves it. Which it is.
    std::function<std::string(const std::string&)> projection;
    std::function<void(const std::string& uuid, const std::string& items)> annotations;   // a design's call-outs (JSON)
    std::function<void(const std::string&)> nextMenu;   // the entry the next menu is answered with ("" closes it)
    std::function<std::string()> menus;                 // JSON: the menus that came up since last asked
    std::function<std::string()> triggered;             // JSON: the commands run since last asked
    std::function<std::string()> uiState;                               // JSON
    std::function<std::string(const std::string&)> agentMarkup;          // app-local inbox; never reserves a design
    std::function<std::string()> modals;                                // JSON: the dialogs that came up, since last asked (CLEANCAD_TEST_MODALS)
    std::function<std::string()> commandSpecs;                          // JSON: every command, and what its dialog asks for
    // Where a sketch dimension's value is drawn in the view (the sketch being edited): JSON [x, y]
    // (logical px) or null.
    std::function<std::string(const std::string& dimension)> dimensionLabel;
    // Plays a motion or a drag in the window, frame by frame (MainWindow::play): the spec as JSON.
    std::function<void(const std::string& spec)> play;
    std::function<std::string()> playStats;   // JSON: frames, times; "done" when it has ended
    std::function<void()> playStop;
    // The Agent Activity panel: an event for it (JSON), a question's answer (JSON, "null" till
    // there is one), and the picks set aside.
    std::function<void(const std::string& event)> activity;
    std::function<std::string(int id)> activityAnswer;
    std::function<std::string(bool clear)> activityPicks;
};

AppHooks& appHooks();

// Every hook (but quit, which any thread may call) made to run on the app's main thread whatever thread calls it: from another
// (a script's entry) the call is carried there and waited for (cc::doc::onMain: its result or its exception back, the caller's
// GIL let go meanwhile); on the main thread it runs as it is. Those that show the window's design as it is now (a screenshot, a
// view, a click, a pick: MainWindow::refreshNow) first wait for its current result on the calling thread, so the main thread
// doesn't wait for the rebuild. The app calls this once it has filled them in, before Python starts.
void carryHooksToMainThread(AppHooks& hooks);

// Registers the _cleancad module as a builtin; call before Py_Initialize (embedding only).
void registerBuiltinModule();

} // namespace cc::py
