#pragma once
#include "cc/doc/AgentReservations.h"

// A design document. Every change is an *op* (a name and JSON arguments) applied through
// apply(): the UI, the Python API and crash recovery all go through it, so they can't drift.
//
//   doc.apply("param.add", {{"name", "w"}, {"expression", "40 mm"}});
//   doc.apply("feature.add", {{"type", "extrude"}, {"data", {...}}});
//
// Each op makes a new immutable Definition (cheap: features are shared), pushes the old one on
// the undo stack, appends the op to the journal (so a crash loses nothing), and asks the
// regenerator for a new result on its worker thread.
//
// Ops (args):
//   param.add {name, expression, unit?: length|angle|unitless, comment?}
//   param.set {name, expression}          param.comment {name, comment}
//   param.remove {name}                   param.rename {from, to}
//   feature.add {type, data, name?, after?: feature|null (null = at the start), label?: the undo step's (default "Add <name>")}
//   feature.edit {feature, data}          (data is merged into the feature's data)
//   feature.delete {feature}              feature.rename {feature, name}
//   feature.suppress {feature, suppressed?: true}
//   feature.disregard_warning {feature, disregard?: true, messages?}  (its warnings set aside by text; false: shown again)
//   feature.move {feature, after: feature|null}
//   timeline.rollback {to: feature|null}  (null = end of timeline; else the marker goes after `to`)
//   body.rename {body, name}              body.opacity {body, opacity: 0..1}
//
// Face / edge / vertex references in feature data may be given by topology index
// ({"body", "edge": 17}, or a selection item {"body", "kind", "topo"}): feature.add and
// feature.edit turn them into persistent references against the model before the feature
// (docs/phase4/NAMING.md), and the journal records that form.
//   doc.rename {name}
// Components, occurrences and poses: the header of AssemblyOps.cpp.
//
// An assembly (Definition::kind) refuses what models: features other than joints, joint origins, rigid groups, motion links,
// inserted designs, construction planes / axes / points and standard parts made as components of their own; and sketch.edit,
// material.*, design.flatten, component.from_bodies. It's saved as .cca; a part as .ccd.
//
// Threads (cc/doc/MainThread.h): a document the app's window shows is the main thread's (setMainOwned). Called from another
// thread (a script's entry), what changes it (apply, undo / redo, transactions, a preview's definition, saving, the journal,
// the live assembly) or reads what only the main thread keeps (the undo history, the transaction, pending positions) is
// carried to the main thread and waited for; what reads what it's built (definition(), generation(), result(), modified(),
// path(), fork(), a preview's regeneration) runs where it's asked: a definition is an immutable snapshot, results come from
// the regenerator. An op that binds references against the model waits for the current result on the calling thread first,
// so the main thread seldom waits for a rebuild for it. Any other document is its user's, on one thread at a time.

#include "cc/doc/Definition.h"
#include "cc/doc/MainThread.h"
#include "cc/doc/Regen.h"

#include <atomic>
#include <cstdio>
#include <filesystem>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <stdexcept>
#include <string>
#include <vector>

namespace cc::doc {

class OpError : public std::runtime_error {
public:
    using std::runtime_error::runtime_error;
    OpError(const std::string& what, std::vector<std::string> ids) : std::runtime_error(what), related(std::move(ids)) {}
    // What it's about, by id: a sketch edit refused for a conflict names the constraints and
    // dimensions it conflicts with (the sketch editor shows them red).
    std::vector<std::string> related;
};

class Document : public std::enable_shared_from_this<Document> {
public:
    // kind: "part" (anything) or "assembly" (only assembles: see Definition::kind). Fixed for the document's life.
    explicit Document(std::string name = "Untitled", std::string kind = "part");
    ~Document();
    Document(const Document&) = delete;
    Document& operator=(const Document&) = delete;

    // A separate document with this one's definition and no history, sharing its cache (cc.variants). Any thread.
    std::unique_ptr<Document> fork(std::string name = {}) const;

    // A read-only, unshown handle to the last completed model. Shares immutable geometry, starts no worker and never
    // reserves the source. Later source changes do not change this snapshot. Poses are the captured/rebuilt positions.
    std::shared_ptr<Document> snapshot() const;
    bool readOnly() const { return bool(m_snapshot); }
    Json snapshotInfo() const { return m_snapshotInfo; }
    void requireWritable() const;

    // Session checkpoints share definitions, not geometry. Capture never regenerates. Comparison is explicit and
    // may run on a worker; restoring is one ordinary, journaled operation. Durable history remains Project versions.
    uint64_t checkpoint(std::string label = "Checkpoint");
    Json checkpoints() const;
    DefinitionPtr checkpointDefinition(uint64_t id) const;
    RegenResultPtr checkpointResult(uint64_t id, const std::atomic<uint64_t>* cancel = nullptr) const;
    void restoreCheckpoint(uint64_t id);
    // Runtime identity, independent of the file UUID (copies can share that UUID).
    const std::string& checkScope() const { return m_checkScope; }

    // ---- Changes
    Json apply(std::string_view op, const Json& args);   // throws OpError; the document is unchanged then
    Json apply(std::string_view op, Json&& args);        // (the same, its arguments moved in: tens of MB not copied)
    // Builds what `op` would make without committing it (no undo step, no journal): for a
    // dialog's live preview. Runs the regeneration on the calling thread (upstream features
    // come from the cache).
    RegenResultPtr preview(std::string_view op, const Json& args);
    // The same in two steps, for a preview built off the calling thread: the definition `op`
    // would make (here: cheap), then its regeneration (any thread; upstream from the cache).
    DefinitionPtr previewDefinition(std::string_view op, const Json& args);
    RegenResultPtr regeneratePreview(const DefinitionPtr& def, uint64_t generation);
    bool undo();
    bool redo();
    bool canUndo() const;   // (moves pending: undo takes one back)
    bool canRedo() const;
    std::string undoLabel() const;
    size_t undoDepth() const;
    std::string redoLabel() const;

    // Groups ops into one undo step. Nestable; abort restores the state at the outermost begin.
    void beginTransaction(std::string label);
    void commitTransaction();
    void abortTransaction();
    bool inTransaction() const;
    // Ops while held ask for no rebuild each (a batch of hundreds of inserts: each one's rebuild of the whole assembly was
    // superseded by the next at once); the last release asks for one. A wait for the result (an op that binds against the
    // model, a script reading it) builds what there is meanwhile. Nestable, any thread.
    void holdRegen();
    void releaseRegen();
    Json buildStats() const { return readOnly() ? Json{{"read_only", true}, {"features_built", 0}} : m_regen->cache().buildStats(); }
    struct RegenHold {
        explicit RegenHold(Document& d) : doc(d) { doc.holdRegen(); }
        ~RegenHold() { doc.releaseRegen(); }
        RegenHold(const RegenHold&) = delete;
        RegenHold& operator=(const RegenHold&) = delete;
        Document& doc;
    };

    // ---- State
    DefinitionPtr definition() const
    {
        std::lock_guard lock(m_defMutex);
        return m_def;
    }
    uint64_t generation() const { return m_generation; }
    // The newest result. wait = true blocks until the current generation is built.
    RegenResultPtr result(bool wait = true);
    // Called (on the worker thread) whenever a new result is ready.
    void setResultCallback(Regenerator::Callback cb);
    // Tessellations are also cached on disk (the app turns this on; shared between documents).
    void setMeshDiskCache(std::shared_ptr<cc::kernel::MeshDiskCache> disk) { requireWritable(); m_regen->cache().setDiskCache(std::move(disk)); }
    // Results not meshed (Regenerator::setTessellate): a design opened only to be read and saved again, never drawn.
    void setTessellate(bool on) { requireWritable(); m_regen->setTessellate(on); }
    bool modified() const { return m_modified; }

    // The window shows it: from now on it's changed only on the main thread (see Threads, above). Never undone.
    // (Its results meshed as they're built from now on, for the window to draw: a result already here without meshes is built
    // again, from the cache, with them.)
    void setMainOwned();
    bool mainOwned() const { return m_mainOwned; }

    // ---- The assembly, live (cc/doc/Assembly.h): solving on this thread, nothing regenerated
    // and nothing committed until commitAssembly. Rebuilt from the newest result when the
    // document has changed (what wasn't committed is then gone). Null: no occurrences or joints.
    LiveAssembly* assembly();
    // The live assembly if there is one for this very assembly (no waiting): where things are now,
    // for whoever shows that result again. Null: its poses are the assembly's own.
    // (An op that changed nothing placed kept the moves not captured: the newer result's assembly is taken on by it then.)
    const LiveAssembly* liveFor(const Assembly* a) const;
    // Called when the live assembly has moved something (and told which); the listener calls clearChanged().
    void setAssemblyListener(LiveAssembly::Listener l);
    // Commits where the live assembly is as one op (assembly.pose). False: nothing to commit.
    bool commitAssembly(const std::string& label = "Move");

    // ---- Positions not captured yet (Fusion's Capture Position / Revert)
    // Moves made live (a drag, a jog, a drive not committed) are pending: shown, not in the definition. Capture keeps
    // them as a Position feature on the timeline (Fusion's: "Position1", ...; feature.add of type "position" at the
    // marker, labelled "Capture Position": one undo step; rolled back past, suppressed or deleted, the parts stand as
    // before it; nothing rebuilt); Revert puts every part back where the design has it (the timeline's latest Position,
    // else the stored placements). Anything else that changes the design (an op, a transaction, a view marker, redo)
    // settles them first, as the prompt says ("capture" | "revert"; with none set: revert, what wasn't committed is gone,
    // as ever), except ops that change nothing placed or built (viewOnlyOp: a named view, a colour, a section, a folder,
    // a name): the moves stay pending across them. Saving captures them. Undo while they're pending takes back the latest
    // pending move instead (LiveAssembly::undoStep).
    bool positionPending() const;
    std::vector<std::string> positionMoved() const;   // the occurrences' paths that are off where the design has them
    std::string capturePosition();   // the Position feature's name; empty: nothing pending
    bool revertPosition();    // false: nothing pending
    // Ops that change nothing placed and nothing built: pending moves aren't settled before them (Document::apply).
    static bool viewOnlyOp(std::string_view op);
    using PositionPrompt = std::function<std::string(const std::string& why)>;   // why: what's about to happen
    void setPositionPrompt(PositionPrompt prompt) { m_positionPrompt = std::move(prompt); }

    // A view marker, as Fusion's while a sketch back in the timeline is edited: results are built
    // with the timeline rolled back to just after `feature` (later features show rolled back, the
    // model is as it was there). Only the view: the definition, its marker, the undo history and
    // the journal are unchanged. Follows the feature through moves; empty clears it.
    // through = false: rolled back to just before it (a feature being edited, as Fusion's and SolidWorks': the model it's
    // built on, its preview over it). Previews are built through it either way, and no further.
    void setViewMarker(std::string afterFeature, bool through = true);
    const std::string& viewMarker() const { return m_viewAfter; }

    // ---- Files
    void save(const std::filesystem::path& path);         // .ccd (a part) or .cca (an assembly): the other refuses
    // As save, but the file is written off this thread: what's needed at once comes back (its built bodies as prepareExternal
    // hands them on, and its version), the file replaced whole once written (a temporary renamed over it: a crash mid-write
    // leaves it as it was), and meanwhile what reads it is answered from this or waits (Project.h beginPendingWrite).
    // previousBodies: the bodies the file holds as an insert of it has them (their blobs kept for bodies that didn't change,
    // the file's built.json not read back). For a design nobody's shown (an Update's sub-assembly): empty `prepared` if it
    // isn't built through (then saved as save does).
    struct BackgroundSave {
        Json prepared;
        std::string version;
    };
    BackgroundSave saveInBackground(const std::filesystem::path& path, const Json* previousBodies = nullptr);
    // tessellate false: its results never meshed (a design opened only to be read and saved: Document::setTessellate).
    static std::unique_ptr<Document> open(const std::filesystem::path& path, bool tessellate = false);
    // On the document's owning thread. Never wait for a build or use a temporary rollback/unsaved result.
    // The version is from the actual design.json read/written, not the current file's timestamp.
    std::pair<std::string, RegenResultPtr> savedGitGeometry();
    // The built state kept in a design's file (cc/doc/StateFile.h) put in this one's cache: its next regeneration builds
    // nothing it holds. Nothing (built as before) when the file has none or it doesn't read.
    void seedFromFile(const std::filesystem::path& path);
    // The latest rebuild's state kept beside the journal (written off the main thread, once a result), so a recovery after a
    // crash or a restart builds only what came after it (Document::recover seeds from it). The app calls it when it's idle.
    // whenStill: only once the latest result is the one the call before saw (the app asks every couple of seconds, every
    // design it shows, the tabs not in front too: an agent's designs worked on in the background had none kept).
    void keepStateForRecovery(bool whenStill = false);
    // The app is closing with this design unsaved: it comes back next start as it is now, nothing replayed or built. The
    // journal restarted with the definition as it is (its ops gone: the undo history doesn't outlive the app, as Fusion's
    // doesn't) and the latest result's state written beside it before this returns (the background write's thread dies with
    // the process). Rear Pulley's 1,081 ops had replayed for 62 s on every start.
    void keepForNextStart();
    // What a .ccd holds, unbuilt. Throws OpError.
    static std::shared_ptr<const Definition> readDefinition(const std::filesystem::path& path);
    std::filesystem::path path() const
    {
        std::lock_guard lock(m_defMutex);
        return m_path;
    }

    // ---- Crash journal
    // Starts journaling into `journalPath`: every op is appended (and flushed to the OS) before
    // apply() returns. A clean close() removes it.
    void startJournal(const std::filesystem::path& journalPath);
    const std::filesystem::path& journalPath() const { return m_journalPath; }
    void close();   // ends the journal (deleted: nothing to recover)
    // Rebuilds a document from a journal left by a crash. Any thread may (the app recovers off its main thread, the window
    // up meanwhile): it's on the progress board ("Recovering <design>", op n of m). `prepare` sees the new document before
    // anything's replayed (a mesh disk cache given it); `keepGoing` is asked before each op: false stops it, nothing
    // returned (null) and the journal left as it is.
    static std::unique_ptr<Document> recover(const std::filesystem::path& journalPath,
                                             const std::function<void(Document&)>& prepare = {},
                                             const std::function<bool()>& keepGoing = {});
    // A .ccd's design.json as it is, and written back (atomically: a crash mid-write never leaves half a file).
    static std::string readDesignText(const std::filesystem::path& path);
    // built: what it built, kept beside it ("built.json": cc/doc/Project.h builtSnapshot), when the save had it.
    // built: built.json; state: the built state (cc/doc/StateFile.h: "state.json", "state.bin").
    static void writeDesignText(const std::filesystem::path& path, const std::string& json, const std::string* built = nullptr,
                                const std::pair<std::string, std::string>* state = nullptr);
    static std::filesystem::path defaultRecoveryDir();

private:
    struct Checkpoint {
        uint64_t id;
        DefinitionPtr definition;
        std::string label, agent;
        int64_t time;
    };
    mutable std::mutex m_checkpointsMutex;
    std::string m_checkScope = newUuid();
    std::vector<Checkpoint> m_checkpoints;
    uint64_t m_nextCheckpoint = 0;
    uint64_t rememberCheckpoint(DefinitionPtr definition, std::string label);
    struct UndoStep {
        DefinitionPtr def;
        std::string label;
        RegenResultPtr geometry;   // Lock / Unlock retains exactly the same built geometry across undo / redo
        std::shared_ptr<LiveAssembly> live;   // the pending positions/history before that toggle
    };

    // `args` may be rewritten (references bound) into the form the journal records.
    Json applyUnjournaled(std::string_view op, Json& args);
    std::shared_ptr<const ModelState> stateBefore(size_t index);
    // The model as it's shown, for ops that only say how it looks (appearance, material, selection sets, sections): the
    // latest result's while a rebuild is on its way (what was clicked is what's on screen; waiting for the rebuild there
    // froze the window 2.2 s under a face painted just after an edit), else the timeline's end (stateBefore).
    std::shared_ptr<const ModelState> shownState();
    void bindAssemblyContext(FeatureDef& f, Json& args, const Definition& d, size_t at);
    void commitDefinition(Definition next, std::string label, RegenResultPtr geometry = {});
    void writeJournal(const Json& entry);
    void openJournalFile(bool truncate);
    void requestRegen(RegenResultPtr geometry = {});
    void requestDeferredRegen();
    DefinitionPtr viewDefinition() const;   // m_def, rolled back to the view marker if set

    // A call that must be the main thread's, made on another (see Threads).
    bool elsewhere() const
    {
        if (readOnly())
            return false;
        if (!m_mainOwned || onMainThread()) {
            reserveAgentDocument(*this);
            return false;
        }
        accessDocument(*this);
        return true;
    }
    void setDefinition(DefinitionPtr d)
    {
        std::lock_guard lock(m_defMutex);
        m_def = std::move(d);
    }

    // m_def and m_path are written only by the document's own thread (the main thread, once it's mainOwned), under the lock:
    // that thread reads them as they are, others through definition() / path().
    DefinitionPtr m_def;
    Document(RegenResultPtr snapshot, std::filesystem::path sourcePath, uint64_t sourceGeneration);
    RegenResultPtr m_snapshot;
    Json m_snapshotInfo;
    mutable std::mutex m_defMutex;
    std::atomic<bool> m_mainOwned{false};
    std::vector<UndoStep> m_undo;
    std::vector<UndoStep> m_redo;
    int m_txDepth = 0;
    DefinitionPtr m_txStart;
    std::string m_txLabel;
    bool m_txOnlyLocks = true;
    RegenResultPtr m_txGeometry;
    std::shared_ptr<LiveAssembly> m_txLive;
    std::atomic<uint64_t> m_generation{0};
    std::atomic<bool> m_modified{false};
    bool m_replaying = false;
    // A recovery's replay asks for no rebuild per op (the worker had built each step's design, superseded at once): the
    // first wait for a result asks for it, and the replay's end does.
    std::atomic<bool> m_regenDeferred{false};
    std::mutex m_deferredGeometryMutex;
    RegenResultPtr m_deferredGeometry;
    bool m_geometryDeferred = false;   // latest request only refreshed locks; save resolves following geometry
    std::atomic<int> m_regenHold{0};   // holdRegen
    std::string m_viewAfter;
    bool m_viewThrough = true;
    void previewThroughMarker(Definition& d) const;   // a preview's definition rolled back to just after the view marker

    std::filesystem::path m_path;
    std::filesystem::path m_journalPath;
    // The file this design was opened from or last saved to, as it was then (its time and size), with the definition and the
    // result it holds: saved there again, the bodies that didn't change keep the blobs its built.json has (Project.h
    // builtSnapshot), so what inserts it finds them the same and neither reads nor meshes them again.
    struct SavedBase {
        std::filesystem::path path;
        std::filesystem::file_time_type time;
        uintmax_t size = 0;
        DefinitionPtr definition;
        RegenResultPtr result;   // null: opened, not built yet (worked out when saved: the kept state, nothing built)
    };
    std::optional<SavedBase> m_base;
    std::weak_ptr<const Definition> m_gitDefinition;
    std::string m_gitVersion;
    uint64_t m_keptKey = 0;   // the state last kept beside the journal (keepStateForRecovery)
    uint64_t m_stillKey = 0;  // the latest result's key when keepStateForRecovery(whenStill) last looked
    std::shared_ptr<std::atomic<uint64_t>> m_keptWritten = std::make_shared<std::atomic<uint64_t>>(0);   // ... and written
    std::shared_ptr<std::atomic<bool>> m_recoveryWriting = std::make_shared<std::atomic<bool>>(false);
    std::FILE* m_journal = nullptr;
    uint64_t m_journalSeq = 0;

    std::unique_ptr<Regenerator> m_regen;
    std::optional<Definition>* m_capture = nullptr;   // preview: the op's definition goes here
    std::unique_ptr<LiveAssembly> m_live;
    uint64_t m_liveGeneration = 0;
    bool m_liveCarried = false;   // m_live kept across a view-only op: the result of m_liveGeneration takes it on (rebase)
    LiveAssembly::Listener m_liveListener;
    PositionPrompt m_positionPrompt;
    bool m_settling = false;
    void settlePosition(const std::string& why);   // pending moves captured or reverted, as the prompt says
};

} // namespace cc::doc
