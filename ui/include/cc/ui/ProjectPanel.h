#pragma once

// The Data Panel: a folder of designs, with pictures and versions (cc/doc/Project.h). And the panels for what links designs
// together: the Reference Manager and Derive.
//
// "project:folder" (a label), "project:choose", "project:list" (a row per design), "project:versions" (of the current
// row), "project:open", "project:insert", "project:name", "project:save", "project:message".
// "refs:list", "refs:update", "refs:update_all", "refs:pin", "refs:break", "refs:open" (its file in a tab),
// "refs:message".
// "derive:list" (check what to bring), "derive:ok", "derive:message".

#include "cc/ui/ViewTools.h"

#include <QFrame>

#include <filesystem>
#include <functional>
#include <memory>

class QCheckBox;
class QFileSystemWatcher;
class QKeyEvent;
class QToolButton;
class QLabel;
class QTreeWidgetItem;
class QTreeWidget;
class QLineEdit;
class QComboBox;
class QLineEdit;
class QListWidget;
class QPushButton;

namespace cc::doc {
class Document;
}

namespace cc::ui {

class CommandPanel;

class ProjectPanel : public QFrame {
    Q_OBJECT
public:
    struct Host {
        std::function<std::shared_ptr<cc::doc::Document>()> document;
        std::function<void(const QString&)> open;          // a design into the window
        std::function<void(const QString&)> insert;        // into the design in the window
        std::function<void(const QString&)> thumbnail;     // a picture of the view, saved there
        std::function<QString(const QString& title)> chooseFolder;
        std::function<bool(const QString& path)> isOpen;   // in a tab
        std::function<bool(const QString& title, const QString& text)> confirm;
        std::function<bool(const QString& title, const QString& label, QString& text)> askText;
        std::function<void()> saved;                       // the design in the window has just been saved
        std::function<std::vector<std::filesystem::path>()> openPaths;   // the designs open in tabs
        std::function<int(const QString& from, const QString& to)> relink;   // their references to a renamed design, followed
    };
    ProjectPanel(Host host, QWidget* parent);
    void setFolder(const QString& folder);             // the project: a folder of designs and folders
    void enterFolder(const QString& folder);           // somewhere in it
    QString folder() const { return m_folder; }
    void refresh();

protected:
    void keyPressEvent(QKeyEvent* e) override;
    void changeEvent(QEvent* e) override;

private:
    void fillVersions();
    QString currentPath() const;
    QString currentDesign() const;                     // its name, if a design's selected
    QString currentSubfolder() const;                  // its path, if a folder's selected
    void openCurrent();
    void newFolder();
    void renameCurrent();
    void deleteCurrent();
    void promoteCurrent();
    void saveVersion();
    void showListMenu(const QPoint& at);
    void showVersionMenu(const QPoint& at);
    void say(const QString& text);
    Host m_host;
    QString m_root, m_folder, m_listing;
    QLabel* m_folderLabel = nullptr;
    QToolButton* m_up = nullptr;
    QListWidget* m_list = nullptr;
    QLabel* m_empty = nullptr;
    QLabel* m_versionsLabel = nullptr;
    QListWidget* m_versions = nullptr;
    QPushButton* m_open = nullptr;
    QPushButton* m_insert = nullptr;
    QPushButton* m_promote = nullptr;
    QLineEdit* m_name = nullptr;
    QLineEdit* m_comment = nullptr;
    QLabel* m_message = nullptr;
    QFileSystemWatcher* m_watcher = nullptr;
};

class ReferenceTool : public ViewTool {
    Q_OBJECT
public:
    // report: what an update did to the joints and where the parts stand (cc::doc::assemblyChanges), for the window to flag.
    ReferenceTool(ToolHost host, std::function<void(const std::string& feature)> open,
                  std::function<void(const cc::doc::Json&)> report = {});
    ~ReferenceTool() override;
    void modelChanged() override;

private:
    void fill();
    std::string current() const;
    void run(const std::function<void(cc::doc::Document&, const std::string&)>& fn);
    void reportUpdate(const cc::doc::Json& r);   // in the readout, and to the window
    void locate(bool searchFolder);
    bool m_locating = false;
    std::function<void(const cc::doc::Json&)> m_report;
    CommandPanel* m_panel = nullptr;
    QListWidget* m_list = nullptr;
    QLabel* m_message = nullptr;
    std::function<void(const std::string&)> m_open;
};

// Utilities > Scripts and Add-ins: the add-ins folder (py/cleancad/addins.py). "scripts:list", "scripts:run", "scripts:stop",
// "scripts:autostart", "scripts:folder", "scripts:refresh", "scripts:message", "scripts:close".
class AddinsTool : public ViewTool {
    Q_OBJECT
public:
    // The embedded Python: run a statement, evaluate an expression to text. (Empty: none in this build.)
    using PythonRun = std::function<bool(const std::string&)>;
    using PythonEval = std::function<std::string(const std::string&)>;
    AddinsTool(ToolHost host, PythonRun run, PythonEval eval);
    ~AddinsTool() override;

private:
    void fill();
    QString currentName() const;
    PythonRun m_run;
    PythonEval m_eval;
    CommandPanel* m_panel = nullptr;
    QListWidget* m_list = nullptr;
    QCheckBox* m_autostart = nullptr;
    QLabel* m_message = nullptr;
};

// Modify > Configurations: the table of them. "config:tree" (a row a configuration, a column a parameter or a feature's state), "config:name" + "config:add",
// "config:activate", "config:delete", "config:column" + "config:add_column", "config:remove_column" (the selected cell's), "config:message", "config:close".
class ConfigurationsTool : public ViewTool {
    Q_OBJECT
public:
    explicit ConfigurationsTool(ToolHost host);
    ~ConfigurationsTool() override;
    void modelChanged() override;

private:
    void fill();
    void apply(const char* op, cc::doc::Json args);
    void cellEdited(QTreeWidgetItem* item, int column);
    std::string current() const;
    CommandPanel* m_panel = nullptr;
    QTreeWidget* m_tree = nullptr;
    QLineEdit* m_name = nullptr;
    QComboBox* m_column = nullptr;
    QLabel* m_message = nullptr;
    std::vector<std::string> m_columns;   // the tree's columns after the first ones: a parameter's name, or "feature:<id>"
    int m_firstData = 1;                  // the first of those (1, or 2 with the Timeline column)
    bool m_filling = false;
};

// Inspect > Parts List and Weldment > Cut List: what it's made of, kept up to date, and out to CSV. "bom:tree", "bom:export", "bom:message", "bom:close".
class BomTool : public ViewTool {
    Q_OBJECT
public:
    BomTool(ToolHost host, bool cutList);
    ~BomTool() override;
    void modelChanged() override;

private:
    void fill();
    void exportCsv();
    bool m_cutList;
    uint64_t m_generation = 0;
    CommandPanel* m_panel = nullptr;
    QTreeWidget* m_tree = nullptr;
    QLabel* m_message = nullptr;
};

// Mold > Undercut Analysis: which way each face comes out of a mould along a pull, the undercuts shown on the model. "undercut:pull", "undercut:status", "undercut:close".
class UndercutTool : public ViewTool {
    Q_OBJECT
public:
    explicit UndercutTool(ToolHost host);
    ~UndercutTool() override;
    void modelChanged() override;

private:
    void compute();
    uint64_t m_generation = 0;
    CommandPanel* m_panel = nullptr;
    QComboBox* m_pull = nullptr;
    QLabel* m_status = nullptr;
};

// Insert > Insert Sketch from Assembly (a part): a reference sketch of an assembly this design is in, taken in where it stands
// relative to this part there. "asmsketch:list" (a row each: the sketch, the assembly, the part's place in it), "asmsketch:browse"
// (an assembly elsewhere: cc.app.next_file), "asmsketch:ok", "asmsketch:message".
class AssemblySketchTool : public ViewTool {
    Q_OBJECT
public:
    // ask: a file dialog's answer (an assembly elsewhere); empty if cancelled.
    AssemblySketchTool(ToolHost host, std::function<QString()> ask);
    ~AssemblySketchTool() override;

private:
    void fill(const cc::doc::Json& assemblies, bool replace);
    void apply();
    CommandPanel* m_panel = nullptr;
    QListWidget* m_list = nullptr;
    QLabel* m_message = nullptr;
    std::function<QString()> m_ask;
};

class DeriveTool : public ViewTool {
    Q_OBJECT
public:
    DeriveTool(ToolHost host, const QString& path);
    ~DeriveTool() override;

private:
    void apply();
    CommandPanel* m_panel = nullptr;
    QListWidget* m_list = nullptr;
    QComboBox* m_mirror = nullptr;
    QLabel* m_message = nullptr;
    QString m_path;
};

} // namespace cc::ui
