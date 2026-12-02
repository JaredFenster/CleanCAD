#pragma once

// Fusion's timeline, along the bottom: playback buttons, a feature icon per feature (red on
// error, yellow on warning, faded past the marker or when suppressed), the history marker
// (drag it to roll back), drag a feature to reorder, double-click to edit, right-click menu.
// Click selects a feature, Ctrl+click adds / removes one, Shift+click the run from the last one
// clicked; Delete deletes the selection.
// Branches (cc/doc/Definition.h: Branch): a row each under the main one, coming off it where they branch (a swoop
// down and right from that feature), their name at the end (click: its configuration active); what the active
// configuration doesn't build faded. Right-click a main feature: Branch From Here.

#include "cc/doc/Regen.h"

#include <QWidget>

#include <string>
#include <vector>

class QToolButton;
class QAction;
class QMenu;

namespace cc::ui {

class TimelineStrip;

class TimelineBar : public QWidget {
    Q_OBJECT
public:
    explicit TimelineBar(QWidget* parent = nullptr);
    void setResult(cc::doc::RegenResultPtr r);
    // Positions moved and not captured: Fusion's "Position" marker at the timeline's end (right-click: Capture / Revert).
    void setPositionPending(bool pending);
    void setComponentColorsAction(QAction* action);
    void selectedContextMenu();
    bool hasSelection() const;

signals:
    void capturePosition();
    void revertPosition();
    void rollbackTo(const std::string& feature);   // empty: to the end
    void editFeature(const std::string& id);
    void renameFeature(const std::string& id, const QString& name);
    void renameRequested(const std::string& id);   // asked for a name by the window (scripts can answer it)
    void suppressFeature(const std::string& id, bool suppressed);
    void lockJoint(const std::string& id, bool locked);
    void disregardWarning(const std::string& id, bool disregard);   // its warning set aside (false: shown again)
    void suppressFeatures(const std::vector<std::string>& ids, bool suppressed);   // one undo step
    void deleteFeature(const std::string& id);
    void deleteFeatures(const std::vector<std::string>& ids);   // several at once: one undo step
    void moveFeature(const std::string& id, const std::string& after);   // after empty: to the start
    void selectionChanged(const std::vector<std::string>& ids);   // the features selected, in order
    void groupFeatures(const std::vector<std::string>& ids);
    void ungroup(const std::string& group);
    void collapseGroup(const std::string& group, bool collapsed);
    void branchFrom(const std::string& after);              // a new branch off the main timeline after it (empty: its end)
    void activateConfiguration(const QString& name);        // (a branch's name clicked; empty: the main timeline's)
    void deleteBranch(const std::string& branch);
    void renameBranch(const std::string& branch);

public:
    void setRows(int rows);   // (the strip: how many rows it needs)

private:
    void step(int delta);
    TimelineStrip* m_strip;
    QToolButton* m_play;
    QMenu* m_settingsMenu = nullptr;
};

} // namespace cc::ui
