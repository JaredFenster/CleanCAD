#pragma once

// Fusion's Change Parameters: every parameter of the design, editable in place. Favorites first,
// then the user's, then the model's by the feature that owns them. A change applies when it's
// committed (Enter, Tab, a click away): an undoable op on the document; the model follows in the
// background and the dialog stays open beside it (not modal).

#include "cc/doc/Document.h"
#include "cc/doc/Parameters.h"

#include <QDialog>

#include <memory>
#include <set>
#include <string>

class QComboBox;
class QFrame;
class QLabel;
class QLineEdit;
class QPushButton;
class QTreeWidget;
class QTreeWidgetItem;

namespace cc::ui {

class ParametersDialog : public QDialog {
    Q_OBJECT
public:
    enum Column { ColParameter, ColStar, ColName, ColUnit, ColExpression, ColValue, ColComment, ColCount };

    explicit ParametersDialog(QWidget* parent);

    void setDocument(std::shared_ptr<cc::doc::Document> doc);
    void refresh();   // the document changed: what's shown follows (an edit under way is left alone)
    void themeChanged();
    QStringList parameterNames() const;

protected:
    bool event(QEvent* e) override;
    void keyPressEvent(QKeyEvent* e) override;
    void hideEvent(QHideEvent* e) override;

private:
    friend class ParameterDelegate;
    QTreeWidgetItem* itemFor(const std::string& name) const;
    void applyStyle();
    void rebuild();
    void updateRow(QTreeWidgetItem* item, const cc::doc::ParameterValues& values);
    void applyFilter();
    bool apply(const char* op, const cc::doc::Json& args);
    void cellEdited(QTreeWidgetItem* item, int column);
    void cellClicked(QTreeWidgetItem* item, int column);
    void editCell(const std::string& name, int column, const QString& text = {});
    void editNext(const std::string& name, int column, bool back);
    void startAdd();
    void finishAdd();
    void removeSelected();
    void selectionChanged();
    void showMessage(const QString& text);

    std::shared_ptr<cc::doc::Document> m_doc;
    QTreeWidget* m_tree = nullptr;
    QLineEdit* m_filter = nullptr;
    QPushButton* m_add = nullptr;
    QPushButton* m_remove = nullptr;
    QFrame* m_addForm = nullptr;
    QLineEdit* m_newName = nullptr;
    QLineEdit* m_newExpression = nullptr;
    QLineEdit* m_newComment = nullptr;
    QComboBox* m_newUnit = nullptr;
    QLabel* m_message = nullptr;
    std::string m_structure;        // what the rows are now: rebuilt only when it changes
    std::set<std::string> m_collapsed;   // the groups shut by the user
    QString m_retryText;            // a refused value, back in its editor to be put right
    bool m_updating = false;        // (our own changes to the cells aren't edits)
    std::string m_editName;         // the cell being edited (its editor is open)
    int m_editColumn = -1;
    bool m_refused = false;         // the last edit committed was refused
    std::string m_lastEdited;       // its parameter, by its name now
    std::string m_lastRefusal;      // the cell and text last refused
};

} // namespace cc::ui
