#pragma once

// Fusion's BROWSER: the design's tree (origin, bodies, components, sketches, construction)
// floating on the canvas, with visibility eyes, double-click to edit, inline rename, a context
// menu, and the user's folders (bodies, sketches and components can be filed in folders, nested,
// by drag and drop or "Move to Folder"). Document settings and named views live in UTILITIES.

#include "cc/doc/PartTree.h"
#include "cc/doc/Regen.h"
#include "cc/ui/Canvas.h"

#include <functional>
#include <map>
#include <set>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

class QTreeWidget;
class QTreeWidgetItem;
class QToolButton;

namespace cc::ui {

class BrowserPanel : public CanvasPanel {
    Q_OBJECT
public:
    explicit BrowserPanel(cc::render::Viewport* canvas);
    void setResult(cc::doc::RegenResultPtr r, const std::string& editingSketch);
    // "body:<id>", "sketch:<id>", "plane:<id>", "axis:<id>", "point:<id>", "origin:XY", ...
    bool isHidden(const std::string& key) const { return m_hidden.count(key) > 0 && !m_temporaryShown.count(key); }
    // Shown: neither it nor a folder it is in is hidden.
    bool isShown(const std::string& key) const;
    void renameWhenShown(const std::string& folderId);   // a new folder: its name ready to type
    void setShown(const std::string& key, bool shown);   // as its eye does
    // Change a selection together: one visibility notification, even for thousands of bodies.
    void setShownMany(const std::vector<std::string>& keys, bool shown);
    // Feature sources shown for one tool. Explicit eye/menu changes override this immediately;
    // temporary visibility never enters the document's saved view state. Caller refreshes geometry.
    void setTemporaryShown(std::set<std::string> keys);
    // Fusion's Show All Bodies: every body, occurrence and folder of them shown again (as their eyes would); how many were
    // hidden. The header's eye button ("browser:show_all_bodies", shown while one is hidden) and the Bodies row's menu ask
    // for it (showAllBodiesRequested: the window's command, Shift+V, does it).
    int showAllBodies();
    bool anyBodyHidden() const;
    // Occurrences moved but not captured (Fusion's pending positions): their rows in italics, said in the tooltip.
    void setMoved(std::set<std::string> paths);
    // What's hidden and opened out belongs to a design: kept for it while another is shown.
    struct ViewState {
        std::set<std::string> hidden, consumed, expanded;
        std::string uuid;   // whose it is: setResult starts afresh for any other
    };
    ViewState viewState() const { return {m_hidden, m_consumed, m_expanded, m_uuid}; }
    void setViewState(ViewState state)
    {
        m_hidden = std::move(state.hidden);
        m_consumed = std::move(state.consumed);
        m_expanded = std::move(state.expanded);
        m_uuid = std::move(state.uuid);
        m_temporaryShown.clear();
        m_shownSelected.clear();   // (another design's rows)
    }
    static ViewState defaultViewState() { return {{}, {}, {"doc", "bodies", "sketches", "components"}, {}}; }
    // The designs inserted from files (cc::doc::listReferences' rows): an occurrence of one whose file has changed since is
    // marked amber (its tooltip says so) with an Update button on its row ("browser:update:<path>"), and the header has
    // Update All ("browser:update_all") while anything is out of date. Nothing is redrawn unless a state changed.
    void setReferences(const cc::doc::Json& refs);
    // What's selected in the view, its rows selected here (Fusion's): a body's row for the body or any face, edge or vertex of
    // it ("<body>" / "<body>@<occurrence path>", the scene's ids; no row of its own: its occurrence's, else the nearest one up),
    // a sketch's for its curves and points ("sketch:<id>/curve:c3"), a plane's, axis', point's, the origin's. The folders
    // above them opened out and the first scrolled into view; kept across the tree's rebuilds. Rows only: the view's
    // selection isn't touched.
    // (cc.app.rows("browser:tree"): each row's "selected", and "open": every row above it opened out.)
    // `hints`: rows that stand for the objects under them (parts picked whole: a click in the view, their rows clicked),
    // chosen for them instead of their own rows.
    void showSelected(const std::vector<std::string>& objects, const std::vector<std::string>& references,
                      const std::vector<std::string>& hints = {});
    // The rows selected now, by key ("occurrence:o2", "pose:Open", ...).
    QStringList selectedKeys() const;
    void selectedContextMenu();

    // An assembly inserted rigid (a .cca: one snapshot of all its parts' bodies) is shown as its own design has it: under its
    // occurrence a row for each of its occurrences ("part:<path>#<its path there>", "#" again into a rigid insert inside it),
    // a part file's bodies under that part's row; worked out off this thread from the sub-assembly's file (cc/doc/PartTree.h)
    // and shown when it comes. A part's rows (and a big part's bodies) are made when it's opened out.
    // The file of the design shown (an insert's relative source is found from it).
    void setDocumentPath(const std::string& path) { m_docPath = path; }
    // An object ("<body>@<path>") as the tree has it, from the top down: its occurrences ("occurrence:<path>"), the part rows
    // it's in ("part:..."), then its own row ("body:<object>"). Rows or not.
    std::vector<std::string> chainOf(const std::string& object) const;
    // The lowest-level part file an object is of: that row's key and every body of it (scene object ids); empty when none
    // (a body of the design itself). A part row of a rigid sub-assembly, else the occurrence the body is placed by.
    std::pair<std::string, std::vector<std::string>> partOf(const std::string& object) const;
    bool partPending(const std::string& object) const;
    // The bodies a row stands for (scene object ids): a part row's, an occurrence's (placed by it and by what's in it).
    std::vector<std::string> bodiesOf(const std::string& key) const;
    // Does row `key` hold this object (its row, or one above it)?
    bool holds(const std::string& key, const std::string& object) const;
    // The sub-assembly trees known now (insert feature id -> tree), and how many are still being worked out.
    const std::map<std::string, cc::doc::PartTreePtr>& partTrees() const { return m_trees; }
    int partTreesPending() const { return m_treesPending; }

signals:
    void partTreesChanged();   // an asynchronous tree arrived: retry a part click that was waiting for it
    void editSketch(const std::string& id);
    void sketchClicked(const std::string& id);   // a sketch's row clicked (not its eye): an open Extrude takes its profiles
    void visibilityChanged();
    void renameFeature(const std::string& id, const QString& name);
    void renameBody(const std::string& id, const QString& name);
    void renameDocument(const QString& name);
    void deleteFeature(const std::string& id);
    void editFeature(const std::string& id);
    // A command run on this body, as if it were selected first (appearance, move, remove, ...).
    void commandOnBody(const QString& command, const std::string& body);
    void isolate(const std::string& body);   // empty: everything shown again
    void editSection(const std::string& id);
    void activateComponent(const std::string& component);   // "": the root
    void newComponent(const std::string& parent);
    void renameOccurrence(const std::string& path, const QString& name);
    void groundOccurrence(const std::string& path, bool grounded);
    void copyOccurrence(const std::string& path);
    void deleteOccurrence(const std::string& path);
    // Fusion's Replace Component: another design's file shown there instead (asked for; all its placements or just this one).
    void replaceOccurrence(const std::string& path);
    // Fusion's assembly Mirror: its mirror image as a component of its own (the plane asked for).
    void mirrorOccurrence(const std::string& path);
    // Named poses (the Poses folder: a row each; double-click switches): placed so, kept from where things stand now (a new
    // one, or that one again), renamed, deleted.
    void activatePose(const std::string& name);
    void savePose(const std::string& name);   // "": asks a name
    void renamePose(const std::string& name, const QString& to);
    void deletePose(const std::string& name);
    // An inserted design's occurrence: its file opened in a tab of its own.
    void openDesign(const QString& path);
    void deleteSection(const std::string& id);
    void renameSection(const std::string& id, const QString& name);
    void bodyOpacity(const std::string& id, double opacity);
    void createFolder(const QString& kind, const QString& parent);   // kind: bodies | sketches | components
    void renameFolder(const QString& id, const QString& name);
    void deleteFolder(const QString& id);
    void moveToFolder(const QStringList& keys, const QString& folder);   // folder "": the top
    void updateReference(const std::string& ref);   // an inserted design brought in again from its file; "": every one
    void showAllBodiesRequested();
    // A part row clicked (a part file of a rigid sub-assembly): its bodies selected in the view, the row standing for them.
    void selectBodies(const std::vector<std::string>& objects, const std::string& key);
    // A body row can fill a tool's body selection without an extra viewport pick.
    void bodyClicked(const std::string& object);
    // The Joints folder (joints, as-built joints, rigid groups, motion links): a joint's row clicked shows its jog handles
    // (as its glyph clicked); its menu's Suppress / Unsuppress and Drive.
    void jointClicked(const std::string& feature);
    void suppressFeature(const std::string& id, bool suppressed);
    void driveJoint(const std::string& id);
    void lockJoint(const std::string& id, bool locked);

protected:
    bool eventFilter(QObject* o, QEvent* e) override;

private:
    friend class BrowserTree;
    void rebuild();
    void contextMenu(const QPoint& at);
    QTreeWidgetItem* add(QTreeWidgetItem* parent, const QString& label, const QString& icon, const QString& key,
                         bool eye, const QString& kind = {});
    // The kind's folders under `top`, then each item in its folder (or under `top`).
    struct Entry {
        QString key, label, icon;
        bool error = false, bold = false;
    };
    void fillWithFolders(QTreeWidgetItem* top, const QString& kind, const std::vector<Entry>& entries);
    void fitHeight();
    void drop(QTreeWidgetItem* target, const QList<QTreeWidgetItem*>& items);
    void toggle(QTreeWidgetItem* it, bool hide);
    bool isHideable(const QString& key) const;
    bool isBodyKey(const std::string& key) const;   // a body, an occurrence, a folder of them, their kinds' folders
    void updateShowAll();
public:
    void setIsolated(const std::string& body)
    {
        m_isolated = body;
        updateShowAll();
    }
private:
    std::string m_isolated;

    QTreeWidget* m_tree;
    QToolButton* m_collapse;
    QToolButton* m_updateAll;
    QToolButton* m_showAll;
    // The references by the component they fill: the first out of date there, else the first.
    struct Reference {
        std::string id, name, state, path;
    };
    std::map<std::string, Reference> m_references;
    std::string m_referencesSeen;   // (what they were: unchanged, nothing's rebuilt)
    std::set<std::string> m_moved;  // occurrences' paths moved, not captured
    cc::doc::RegenResultPtr m_result;
    std::string m_editing;
    std::string m_uuid;                   // the design shown: its own visibility
    std::set<std::string> m_hidden;
    std::set<std::string> m_temporaryShown;
    std::set<std::string> m_consumed;     // sketches a later feature uses (Fusion hides them then)
    std::set<std::string> m_expanded{"doc", "bodies", "sketches", "components"};
    std::string m_renameFolder;
    bool m_rebuilding = false;
    // Rows by key (the first of a key), and rows whose children are made when they're opened out.
    std::unordered_map<std::string, QTreeWidgetItem*> m_rows;
    std::unordered_map<QTreeWidgetItem*, std::function<void(QTreeWidgetItem*)>> m_lazy;
    void fill(QTreeWidgetItem* it);              // its children made, if they're still to be
    void restoreExpanded(QTreeWidgetItem* it);   // opened out as the user left it, and so on down
    void addPartNode(QTreeWidgetItem* parent, const cc::doc::PartTreePtr& tree, const std::string& feature, const std::string& path, int node);
    void addBodyRows(QTreeWidgetItem* parent, const std::vector<std::string>& ids, const std::string& path);
    std::string m_docPath;
    std::map<std::string, cc::doc::PartTreePtr> m_trees;   // insert feature id -> its parts (known ones; null: none)
    std::set<std::string> m_treesAsked;                    // (being worked out: by tree key)
    int m_treesPending = 0;
    void updateTrees();   // what's known taken, what isn't asked for
    bool anyPartHidden() const;
    std::vector<std::string> visibilityParents(const std::string& key) const;
    std::vector<std::string> m_shownSelected;   // the rows showSelected chose (keys)
    void selectRows(bool reveal);
};

} // namespace cc::ui
