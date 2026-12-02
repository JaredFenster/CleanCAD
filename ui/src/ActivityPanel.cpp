#include "cc/ui/ActivityPanel.h"

#include "cc/ui/Theme.h"

#include <QDateTime>
#include <QFontDatabase>
#include <QFrame>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QLabel>
#include <QLayoutItem>
#include <QLineEdit>
#include <QPushButton>
#include <QTreeWidget>
#include <QVBoxLayout>

namespace cc::ui {

using cc::doc::Json;

namespace {

constexpr int kMaxEntries = 300;
constexpr int kMaxLines = 60;       // of an entry's source or output, shown

QString fromJson(const Json& e, const char* key)
{
    return e.contains(key) && e[key].is_string() ? QString::fromStdString(e[key].get<std::string>()) : QString();
}

void addLines(QTreeWidgetItem* parent, const QString& text, const QColor& color, const QFont& font)
{
    QStringList lines = text.split('\n');
    while (!lines.isEmpty() && lines.last().trimmed().isEmpty())
        lines.removeLast();
    const int total = int(lines.size());
    for (int i = 0; i < total && i < kMaxLines; ++i) {
        auto* it = new QTreeWidgetItem(parent);
        it->setText(0, lines[i]);
        it->setForeground(0, color);
        it->setFont(0, font);
    }
    if (total > kMaxLines) {
        auto* it = new QTreeWidgetItem(parent);
        it->setText(0, QObject::tr("... %1 more lines").arg(total - kMaxLines));
        it->setForeground(0, color);
    }
}

} // namespace

ActivityPanel::ActivityPanel(QWidget* parent) : QDockWidget(tr("Agent Activity"), parent)
{
    setObjectName("activity:panel");
    setFeatures(QDockWidget::DockWidgetClosable | QDockWidget::DockWidgetMovable);
    setAllowedAreas(Qt::LeftDockWidgetArea | Qt::RightDockWidgetArea);
    setMinimumWidth(280);

    auto* body = new QWidget(this);
    auto* v = new QVBoxLayout(body);
    v->setContentsMargins(8, 8, 8, 8);
    v->setSpacing(8);

    // A question, on top while it's open.
    m_question = new QFrame(body);
    m_question->setObjectName("activity:question");
    auto* q = new QVBoxLayout(m_question);
    q->setContentsMargins(10, 8, 10, 8);
    q->setSpacing(6);
    m_message = new QLabel(m_question);
    m_message->setObjectName("activity:message");
    m_message->setWordWrap(true);
    m_message->setTextInteractionFlags(Qt::TextSelectableByMouse);
    q->addWidget(m_message);
    m_answer = new QLineEdit(m_question);
    m_answer->setObjectName("activity:answer");
    connect(m_answer, &QLineEdit::returnPressed, this, [this] { m_ok->click(); });
    q->addWidget(m_answer);
    m_choices = new QWidget(m_question);
    m_choiceRow = new QHBoxLayout(m_choices);
    m_choiceRow->setContentsMargins(0, 0, 0, 0);
    m_choiceRow->setSpacing(4);
    q->addWidget(m_choices);
    auto* buttons = new QHBoxLayout;
    buttons->addStretch(1);
    m_ok = new QPushButton(tr("OK"), m_question);
    m_ok->setObjectName("activity:ok");
    m_cancel = new QPushButton(tr("Skip"), m_question);
    m_cancel->setObjectName("activity:cancel");
    m_cancel->setToolTip(tr("Tell the agent you'd rather not answer"));
    buttons->addWidget(m_ok);
    buttons->addWidget(m_cancel);
    q->addLayout(buttons);
    connect(m_ok, &QPushButton::clicked, this, [this] {
        if (!m_askingPick.isEmpty())
            answerWith({{"answer", nullptr}, {"cancelled", false}, {"picked", true}});
        else
            answerWith({{"answer", m_answer->text().toStdString()}, {"cancelled", false}});
    });
    connect(m_cancel, &QPushButton::clicked, this, [this] { answerWith({{"answer", nullptr}, {"cancelled", true}}); });
    m_question->hide();
    v->addWidget(m_question);

    // The feed.
    m_feed = new QTreeWidget(body);
    m_feed->setObjectName("activity:feed");
    m_feed->setColumnCount(1);
    m_feed->setHeaderHidden(true);
    m_feed->setRootIsDecorated(true);
    m_feed->setUniformRowHeights(true);
    m_feed->setTextElideMode(Qt::ElideRight);
    m_feed->setSelectionMode(QAbstractItemView::SingleSelection);
    v->addWidget(m_feed, 1);

    // Picks.
    auto* picks = new QHBoxLayout;
    m_picksLabel = new QLabel(body);
    m_picksLabel->setObjectName("activity:picks");
    picks->addWidget(m_picksLabel, 1);
    m_addPick = new QPushButton(tr("Add Selection"), body);
    m_addPick->setObjectName("activity:add_pick");
    m_addPick->setToolTip(tr("Set what's selected aside for an agent (cc.app.picks())"));
    connect(m_addPick, &QPushButton::clicked, this, [this] {
        if (!m_readSelection)
            return;
        for (const Json& item : m_readSelection())
            if (std::find(m_picks.begin(), m_picks.end(), item) == m_picks.end())
                m_picks.push_back(item);
        updatePicks();
    });
    picks->addWidget(m_addPick);
    m_clearPicks = new QPushButton(tr("Clear"), body);
    m_clearPicks->setObjectName("activity:clear_picks");
    connect(m_clearPicks, &QPushButton::clicked, this, [this] { clearPicks(); });
    picks->addWidget(m_clearPicks);
    v->addLayout(picks);

    setWidget(body);
    applyStyle();
    updatePicks();
}

void ActivityPanel::applyStyle()
{
    const theme::Palette& p = theme::pal();
    setStyleSheet(QStringLiteral(
        "QDockWidget { color: %1; }"
        "QDockWidget::title { background: %2; padding: 5px 8px; }"
        "#activity\\:question { background: %3; border: 1px solid %4; border-radius: 3px; }"
        "#activity\\:feed { background: %5; border: 1px solid %6; }"
        "QTreeWidget::item { height: 20px; }")
                      .arg(p.text.name(), p.toolbar.name(), p.card.name(), p.accent.name(), p.field.name(), p.separator.name()));
}

void ActivityPanel::themeChanged()
{
    applyStyle();
}

void ActivityPanel::trim()
{
    while (m_feed->topLevelItemCount() > kMaxEntries) {
        QTreeWidgetItem* gone = m_feed->takeTopLevelItem(0);
        for (auto it = m_entries.begin(); it != m_entries.end();)
            it = it->second == gone ? m_entries.erase(it) : std::next(it);
        delete gone;
    }
}

void ActivityPanel::addEntry(const Json& e)
{
    const QString key = fromJson(e, "key"), client = fromJson(e, "client"), title = fromJson(e, "title");
    auto* it = new QTreeWidgetItem(m_feed);
    const QString when = QDateTime::currentDateTime().toString("HH:mm:ss");
    const QString source = fromJson(e, "source");
    // The first line of what it runs says what it is.
    QString first = source.trimmed().section('\n', 0, 0);
    if (first.isEmpty())
        first = title;
    it->setText(0, when + QStringLiteral("  ") + first);
    it->setToolTip(0, client.isEmpty() ? title : client + QStringLiteral(": ") + title);
    it->setForeground(0, theme::pal().accent);
    it->setData(0, Qt::UserRole, when + QStringLiteral("  ") + first);
    if (!source.trimmed().isEmpty()) {
        QFont mono = QFontDatabase::systemFont(QFontDatabase::FixedFont);
        addLines(it, source.trimmed(), theme::pal().text, mono);
    }
    m_entries[key.toStdString()] = it;
    trim();
    m_feed->scrollToBottom();
}

void ActivityPanel::handle(const Json& e)
{
    const std::string event = e.value("event", "");
    if (event == "entry") {
        addEntry(e);
    } else if (event == "output") {
        const auto it = m_entries.find(e.value("key", ""));
        if (it != m_entries.end()) {
            QFont mono = QFontDatabase::systemFont(QFontDatabase::FixedFont);
            addLines(it->second, fromJson(e, "text"), theme::pal().textDim, mono);
        }
    } else if (event == "end") {
        const auto it = m_entries.find(e.value("key", ""));
        if (it != m_entries.end()) {
            const bool ok = e.value("ok", true);
            const double ms = e.value("ms", 0.0);
            const QString time = ms < 1000 ? QStringLiteral("%1 ms").arg(ms, 0, 'f', 0) : QStringLiteral("%1 s").arg(ms / 1000, 0, 'f', 1);
            it->second->setText(0, it->second->data(0, Qt::UserRole).toString() + QStringLiteral("  (") + time + QChar(')'));
            it->second->setForeground(0, ok ? theme::pal().text : theme::pal().danger);
            const QString error = fromJson(e, "error");
            if (!error.isEmpty()) {
                QFont mono = QFontDatabase::systemFont(QFontDatabase::FixedFont);
                addLines(it->second, error, theme::pal().danger, mono);
                it->second->setExpanded(true);
                m_feed->scrollToItem(it->second);
            }
        }
    } else if (event == "note") {
        auto* it = new QTreeWidgetItem(m_feed);
        it->setText(0, QDateTime::currentDateTime().toString("HH:mm:ss") + QStringLiteral("  ") + fromJson(e, "text"));
        it->setForeground(0, theme::pal().textDim);
        trim();
        m_feed->scrollToBottom();
    } else if (event == "ask") {
        if (m_asking >= 0)   // (one at a time: a second agent's waits behind... it's told it was skipped)
            m_answers[m_asking] = Json{{"answer", nullptr}, {"cancelled", true}};
        m_asking = e.value("id", 0);
        m_message->setText(fromJson(e, "message"));
        m_askingPick = fromJson(e, "pick");
        m_askingCount = e.value("count", 0);
        // What it takes: a pick, one of some choices, or text.
        while (QLayoutItem* old = m_choiceRow->takeAt(0)) {
            delete old->widget();
            delete old;
        }
        const Json choices = e.value("choices", Json::array());
        int n = 0;
        for (const Json& c : choices) {
            const QString text = c.is_string() ? QString::fromStdString(c.get<std::string>()) : QString::fromStdString(c.dump());
            auto* b = new QPushButton(text, m_choices);
            b->setObjectName(QStringLiteral("activity:choice_%1").arg(n++));
            connect(b, &QPushButton::clicked, this, [this, c] { answerWith({{"answer", c}, {"cancelled", false}}); });
            m_choiceRow->addWidget(b);
        }
        m_choiceRow->addStretch(1);
        m_choices->setVisible(n > 0);
        const bool pick = !m_askingPick.isEmpty();
        m_answer->setVisible(!pick && n == 0);
        m_answer->setText(fromJson(e, "default"));
        m_ok->setVisible(n == 0);
        m_ok->setText(pick ? tr("Done") : tr("OK"));
        m_question->show();
        show();
        raise();
        if (pick) {
            emit pickWanted(m_askingPick);
            selectionChanged();
        } else if (n == 0) {
            m_answer->setFocus();
            m_answer->selectAll();
        }
    } else if (event == "cancel") {
        if (e.value("id", -1) == m_asking)
            closeQuestion();
    }
}

void ActivityPanel::selectionChanged()
{
    if (m_asking < 0 || m_askingPick.isEmpty() || !m_readSelection)
        return;
    const int have = int(m_readSelection().size());
    m_ok->setEnabled(m_askingCount > 0 ? have == m_askingCount : have > 0);
}

void ActivityPanel::answerWith(const Json& answer)
{
    if (m_asking < 0)
        return;
    m_answers[m_asking] = answer;
    closeQuestion();
}

void ActivityPanel::closeQuestion()
{
    m_asking = -1;
    m_ok->setEnabled(true);
    m_question->hide();
    if (!m_askingPick.isEmpty()) {
        m_askingPick.clear();
        emit pickWanted({});
    }
}

Json ActivityPanel::answer(int id)
{
    const auto it = m_answers.find(id);
    if (it == m_answers.end())
        return nullptr;
    Json a = std::move(it->second);
    m_answers.erase(it);
    return a;
}

void ActivityPanel::clearPicks()
{
    m_picks = Json::array();
    updatePicks();
}

void ActivityPanel::updatePicks()
{
    m_picksLabel->setText(m_picks.empty() ? tr("No picks") : tr("Picks: %1").arg(m_picks.size()));
    m_clearPicks->setEnabled(!m_picks.empty());
}

} // namespace cc::ui
