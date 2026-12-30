#include "cc/ui/PreferencesDialog.h"
#include "ViewportColours.h"

#include <QButtonGroup>
#include <QCheckBox>
#include <QComboBox>
#include <QColorDialog>
#include <QLineEdit>
#include <QSignalBlocker>
#include <QFormLayout>
#include <QDialogButtonBox>
#include <QGridLayout>
#include <QHBoxLayout>
#include <QIcon>
#include <QLabel>
#include <QPainter>
#include <QPainterPath>
#include <QPixmap>
#include <QPushButton>
#include <QScrollArea>
#include <QSettings>
#include <QTabWidget>
#include <QToolButton>
#include <QLinearGradient>
#include <QVBoxLayout>

namespace cc::ui {

namespace {

// A little solid cube in a body colour's three tones, on either toolbar.
QPixmap bodyChip(const theme::BodyColour& b, bool dark, qreal dpr)
{
    const int n = int(22 * dpr);
    QPixmap pm(n, n);
    pm.fill(Qt::transparent);
    pm.setDevicePixelRatio(dpr);
    QPainter p(&pm);
    p.setRenderHint(QPainter::Antialiasing);
    p.setPen(Qt::NoPen);
    const QPointF top(11, 2), right(20, 7), left(2, 7), mid(11, 12), bottom(11, 21), rb(20, 16), lb(2, 16);
    p.setBrush(dark ? b.midDark : b.midLight);
    p.drawPolygon(QPolygonF({left, mid, bottom, lb}));
    p.setBrush(dark ? b.loDark : b.loLight);
    p.drawPolygon(QPolygonF({right, mid, bottom, rb}));
    p.setBrush(dark ? b.hiDark : b.hiLight);
    p.drawPolygon(QPolygonF({top, right, mid, left}));
    return pm;
}
QPixmap accentChip(const QColor& c, qreal dpr)
{
    const int n = int(22 * dpr);
    QPixmap pm(n, n);
    pm.fill(Qt::transparent);
    pm.setDevicePixelRatio(dpr);
    QPainter p(&pm);
    p.setRenderHint(QPainter::Antialiasing);
    p.setPen(Qt::NoPen);
    p.setBrush(c);
    p.drawEllipse(QRectF(2, 2, 18, 18));
    return pm;
}
// A miniature workspace uses the same surfaces as the actual theme.
QPixmap presetChip(const theme::ThemePreset& preset, qreal dpr)
{
    QPixmap pm(QSize(qRound(280 * dpr), qRound(84 * dpr)));
    pm.setDevicePixelRatio(dpr);
    const auto pl = theme::paletteFor(theme::presetChoice(preset.id));
    pm.fill(pl.canvasBottom);
    QPainter p(&pm);
    p.setRenderHint(QPainter::Antialiasing);
    QLinearGradient bg(0, 22, 0, 84);
    bg.setColorAt(0, pl.canvasTop); bg.setColorAt(1, pl.canvasBottom);
    p.fillRect(QRectF(0, 22, 280, 62), bg);
    p.fillRect(QRectF(0, 0, 280, 10), pl.appBar);
    p.fillRect(QRectF(0, 10, 280, 14), pl.toolbar);
    p.fillRect(QRectF(0, 24, 66, 60), pl.card);
    p.fillRect(QRectF(0, 78, 280, 6), pl.timeline);
    p.setPen(QPen(pl.separator, 1));
    p.drawLine(66, 24, 66, 78); p.drawLine(0, 24, 280, 24);
    for (int i = 0; i < 9; ++i) {
        p.fillRect(QRectF(9 + i * 17, 14, 7, 6), i == 2 ? pl.accent : pl.iconDim);
    }
    for (int i = 0; i < 4; ++i) {
        p.fillRect(QRectF(7, 32 + i * 10, 4, 4), pl.iconDim);
        p.fillRect(QRectF(15, 33 + i * 10, 34 - i * 4, 2), pl.textDim);
    }
    p.setPen(QPen(pl.iconOutline, 1));
    const QColor part = theme::partColourOverride(preset.body);
    const QColor face = part.isValid() ? part : pl.modelBody;
    p.setBrush(face.darker(133));
    p.drawPolygon(QPolygonF({{139, 43}, {184, 54}, {184, 73}, {139, 61}}));
    p.setBrush(face.darker(163));
    p.drawPolygon(QPolygonF({{184, 54}, {220, 41}, {220, 60}, {184, 73}}));
    p.setBrush(face);
    p.drawPolygon(QPolygonF({{139, 43}, {175, 31}, {220, 41}, {184, 54}}));
    p.setPen(QPen(pl.accent, 2));
    p.drawLine(139, 43, 175, 31);
    return pm;
}

// A swatch: a picture and a name, pressed in while chosen.
QPushButton* swatch(const QString& object, const QString& text, QWidget* parent)
{
    auto* b = new QPushButton(text, parent);
    b->setObjectName(object);
    b->setCheckable(true);
    b->setIconSize(QSize(24, 24));
    b->setCursor(Qt::PointingHandCursor);
    b->setMinimumHeight(32);
    b->setStyleSheet(QStringLiteral("QPushButton { text-align: left; padding: 3px 10px 3px 6px; }"));
    return b;
}
QLabel* heading(const QString& text, QWidget* parent)
{
    auto* l = new QLabel(text, parent);
    l->setObjectName("panelSection");
    return l;
}
QLabel* note(const QString& text, QWidget* parent)
{
    auto* l = new QLabel(text, parent);
    l->setWordWrap(true);
    QPalette pal = l->palette();
    pal.setColor(QPalette::WindowText, theme::pal().textDim);
    l->setPalette(pal);
    l->setProperty("dim", true);
    return l;
}

// A live toolbar of the icons, so the choice is seen at once.
class ThemePreview : public QWidget {
public:
    using QWidget::QWidget;
    QSize sizeHint() const override { return {560, 40}; }

protected:
    void paintEvent(QPaintEvent*) override
    {
        QPainter p(this);
        p.setRenderHint(QPainter::Antialiasing);
        const theme::Palette& pl = theme::pal();
        p.setPen(QPen(pl.border, 1));
        p.setBrush(pl.toolbar);
        p.drawRoundedRect(QRectF(rect()).adjusted(0.5, 0.5, -0.5, -0.5), 3, 3);
        static const char* names[] = {"line", "rect", "circle", "arc3", "trim", "dimension", "", "c-coincident", "c-parallel",
                                      "c-tangent", "c-fix", "", "sketch", "extrude", "revolve", "hole", "", "fillet", "chamfer", "shell",
                                      "combine", "", "joint", "measure", "section"};
        int x = 10;
        const int y = (height() - 24) / 2;
        for (const char* n : names) {
            if (!*n) {
                p.setPen(pl.separator);
                p.drawLine(x + 2, y + 2, x + 2, y + 22);
                x += 8;
                continue;
            }
            if (x + 24 > width())
                break;
            theme::icon(QString::fromLatin1(n)).paint(&p, QRect(x, y, 24, 24));
            x += 28;
        }
    }
};

} // namespace

PreferencesDialog::PreferencesDialog(ApplyTheme applyTheme, QWidget* parent) : QDialog(parent), m_apply(std::move(applyTheme))
{
    setObjectName("preferences");
    setWindowTitle(tr("Preferences"));
    resize(760, 680);
    auto* v = new QVBoxLayout(this);
    m_tabs = new QTabWidget(this);
    m_tabs->setObjectName("preferences:tabs");
    m_tabs->addTab(buildTheme(), tr("Theme"));
    m_tabs->addTab(buildInterface(), tr("Interface"));
    m_tabs->addTab(buildGeneral(), tr("General"));
    v->addWidget(m_tabs, 1);
    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Close, this);
    connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::close);
    v->addWidget(buttons);
    themeChanged();
}

void PreferencesDialog::showTab(const QString& tab)
{
    for (int i = 0; i < m_tabs->count(); ++i)
        if (m_tabs->tabText(i).compare(tab, Qt::CaseInsensitive) == 0)
            m_tabs->setCurrentIndex(i);
}

void PreferencesDialog::addPage(QWidget* page, const QString& label) { m_tabs->addTab(page, label); }

QWidget* PreferencesDialog::buildTheme()
{
    auto* scroll = new QScrollArea(this);
    scroll->setObjectName("preferences:theme");
    scroll->setWidgetResizable(true);
    scroll->setFrameShape(QFrame::NoFrame);
    auto* page = new QWidget(scroll);
    page->setObjectName("preferences:themePage");
    auto* v = new QVBoxLayout(page);
    v->setContentsMargins(14, 12, 14, 12);
    v->setSpacing(6);
    auto* colours = new QHBoxLayout;
    auto* colourLabel = heading(tr("Default part colour"), page);
    auto* pick = new QPushButton(tr("Choose…"), page);
    pick->setObjectName("theme:part_colour");
    pick->setIconSize(QSize(22, 22));
    auto* hex = new QLineEdit(page);
    hex->setObjectName("theme:part_hex");
    hex->setAccessibleName(tr("Default part colour in hex"));
    hex->setToolTip(tr("Enter a colour such as %1 and press Enter.").arg(theme::cream.name().toUpper()));
    hex->setFixedWidth(100);
    hex->setMaxLength(7);
    auto* reset = new QPushButton(tr("Reset to cream"), page);
    reset->setObjectName("theme:part_reset");
    for (auto* button : {pick, reset})
        button->setAutoDefault(false);
    colours->addWidget(colourLabel);
    colours->addStretch();
    colours->addWidget(pick);
    colours->addWidget(hex);
    colours->addWidget(reset);
    v->addLayout(colours);
    v->addWidget(note(tr("Applies to unpainted parts and feature previews. Assigned materials and appearances keep their colours."), page));
    auto applyPart = [this](const QColor& colour) {
        if (!colour.isValid())
            return;
        QSettings().setValue(theme::partColourKey, colour.name());
        choose(theme::currentTheme());
    };
    connect(pick, &QPushButton::clicked, this, [this, applyPart] {
        applyPart(QColorDialog::getColor(theme::pal().modelBody, this, tr("Default part colour")));
    });
    connect(reset, &QPushButton::clicked, this, [applyPart] { applyPart(theme::cream); });
    connect(hex, &QLineEdit::editingFinished, this, [hex, applyPart] {
        QString code = hex->text().trimmed();
        if (!code.startsWith('#'))
            code.prepend('#');
        const QColor colour(code);
        if (code.size() == 7 && colour.isValid() && colour.rgb() != theme::pal().modelBody.rgb())
            applyPart(colour);
        hex->setText(theme::pal().modelBody.name().toUpper());
    });
    v->addSpacing(6);
    m_summary = new QLabel(page);
    m_summary->setObjectName("theme:summary");
    v->addWidget(m_summary);
    auto* presets = new QGridLayout;
    presets->setSpacing(10);
    int presetIndex = 0;
    for (const auto& pr : theme::themePresets()) {
        auto* card = new QWidget(page);
        auto* contents = new QVBoxLayout(card);
        contents->setContentsMargins(0, 0, 0, 0);
        contents->setSpacing(3);
        auto* button = new QToolButton(card);
        button->setObjectName(QStringLiteral("theme:preset:%1").arg(presetIndex));
        button->setText(pr.name);
        button->setToolTip(pr.about);
        button->setCheckable(true);
        button->setToolButtonStyle(Qt::ToolButtonTextUnderIcon);
        button->setIconSize(QSize(280, 84));
        button->setMinimumHeight(116);
        button->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
        button->setCursor(Qt::PointingHandCursor);
        connect(button, &QToolButton::clicked, this, [this, id = pr.id] { choose(theme::presetChoice(id)); });
        contents->addWidget(button);
        auto* description = note(pr.about, card);
        description->setMinimumHeight(32);
        contents->addWidget(description);
        m_presets[presetIndex] = button;
        presets->addWidget(card, presetIndex / 2, presetIndex % 2);
        ++presetIndex;
    }
    v->addLayout(presets);
    m_preview = new ThemePreview(page);
    m_preview->setMinimumHeight(40);
    m_preview->setObjectName("theme:preview");
    v->addWidget(m_preview);

    auto* customToggle = new QToolButton(page);
    customToggle->setObjectName("theme:custom_toggle");
    customToggle->setText(tr("Custom colours"));
    customToggle->setToolButtonStyle(Qt::ToolButtonTextBesideIcon);
    customToggle->setArrowType(Qt::RightArrow);
    customToggle->setCheckable(true);
    v->addWidget(customToggle, 0, Qt::AlignLeft);
    auto* custom = new QWidget(page);
    custom->setObjectName("theme:custom");
    auto* customLayout = new QVBoxLayout(custom);
    customLayout->setContentsMargins(0, 0, 0, 0);
    customLayout->setSpacing(6);
    v->addWidget(custom);
    custom->hide();
    connect(customToggle, &QToolButton::toggled, this, [custom, customToggle](bool open) {
        custom->setVisible(open);
        customToggle->setArrowType(open ? Qt::DownArrow : Qt::RightArrow);
    });
    customLayout->addWidget(heading(tr("Light or dark"), page));
    auto* modes = new QHBoxLayout;
    for (const auto& [id, label] : std::vector<std::pair<QString, QString>>{{"light", tr("Light")}, {"dark", tr("Dark")}}) {
        auto* b = swatch("theme:mode:" + id, label, page);
        connect(b, &QPushButton::clicked, this, [this, id = id] {
            theme::ThemeChoice c = theme::currentTheme();
            c.mode = id == QLatin1String("dark") ? theme::Mode::Dark : theme::Mode::Light;
            choose(c);
        });
        b->setStyleSheet(QString());
        b->setMinimumWidth(90);
        m_mode[id] = b;
        modes->addWidget(b);
    }
    modes->addStretch();
    customLayout->addLayout(modes);

    customLayout->addWidget(heading(tr("Bodies and lines"), page));
    auto* bodies = new QGridLayout;
    bodies->setSpacing(4);
    int i = 0;
    for (const theme::BodyColour& b : theme::bodyColours()) {
        auto* s = swatch("theme:body:" + b.id, b.name, page);
        connect(s, &QPushButton::clicked, this, [this, id = b.id] {
            theme::ThemeChoice c = theme::currentTheme();
            c.body = id;
            QSettings().setValue(theme::partColourKey, QStringLiteral("theme"));
            choose(c);
        });
        m_body[b.id] = s;
        s->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
        bodies->addWidget(s, i / 4, i % 4);
        ++i;
    }
    customLayout->addLayout(bodies);

    customLayout->addWidget(heading(tr("Accent"), page));
    auto* accents = new QGridLayout;
    accents->setSpacing(4);
    i = 0;
    for (const theme::AccentColour& a : theme::accentColours()) {
        auto* s = swatch("theme:accent:" + a.id, a.name, page);
        connect(s, &QPushButton::clicked, this, [this, id = a.id] {
            theme::ThemeChoice c = theme::currentTheme();
            c.accent = id;
            c.usage = QStringLiteral("one");
            choose(c);
        });
        m_accent[a.id] = s;
        s->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
        accents->addWidget(s, i / 5, i % 5);
        ++i;
    }
    customLayout->addLayout(accents);

    customLayout->addWidget(heading(tr("Where the icons' accent changes"), page));
    auto* usages = new QHBoxLayout;
    for (const auto& [id, label, tip] : std::vector<std::tuple<QString, QString, QString>>{
             {"one", tr("One accent"), tr("Every tool the same")},
             {"cad", tr("CAD operations"), tr("Neutral metal, blue operations and amber worked faces")},
             {"kind", tr("By kind of tool"), tr("Sketch blue, constraints green, create amber, modify coral, construct teal, inspect violet")},
             {"does", tr("By what it does"), tr("Add in amber, remove in coral, change in violet, draw in blue, constrain in green and inspect in teal")}}) {
        auto* s = swatch("theme:usage:" + id, label, page);
        s->setToolTip(tip);
        s->setStyleSheet(QString());
        s->setMinimumWidth(110);
        connect(s, &QPushButton::clicked, this, [this, id = id] {
            theme::ThemeChoice c = theme::currentTheme();
            c.usage = id;
            choose(c);
        });
        m_usage[id] = s;
        usages->addWidget(s);
    }
    usages->addStretch();
    customLayout->addLayout(usages);

    v->addStretch();
    scroll->setWidget(page);
    return scroll;
}

QWidget* PreferencesDialog::buildInterface()
{
    auto* page = new QWidget(this);
    page->setObjectName("preferences:interface");
    auto* v = new QVBoxLayout(page);
    v->setContentsMargins(16, 14, 16, 14);
    v->addWidget(note(tr("Compact, labeled CAD tools. Changes apply immediately."), page));
    auto* form = new QFormLayout;
    const auto options = theme::interfaceOptions();
    auto* size = new QComboBox(page);
    size->setObjectName("interface:icon_size");
    for (int px : {20, 24, 28, 32}) size->addItem(tr("%1 px").arg(px), px);
    size->setCurrentIndex(size->findData(options.iconSize));
    form->addRow(tr("Main tool icons"), size);
    auto* labels = new QCheckBox(tr("Show names below tools"), page);
    labels->setObjectName("interface:labels");
    labels->setChecked(options.labels);
    form->addRow(tr("Tool labels"), labels);
    auto* layout = new QComboBox(page);
    layout->setObjectName("interface:layout");
    layout->addItem(tr("Workbench — properties below the browser"), true);
    layout->addItem(tr("Precision — properties on the right"), false);
    layout->setCurrentIndex(options.propertiesLeft ? 0 : 1);
    form->addRow(tr("Workspace layout"), layout);
    auto* cursors = new QCheckBox(tr("Show tool and selection cues beside the pointer"), page);
    cursors->setObjectName("interface:cursor_badges");
    cursors->setChecked(options.cursorBadges);
    form->addRow(tr("Cursor feedback"), cursors);
    auto apply = [this, size, labels, layout, cursors] {
        theme::setInterfaceOptions({size->currentData().toInt(), labels->isChecked(), layout->currentData().toBool(), cursors->isChecked()});
        emit interfaceChanged();
    };
    connect(size, &QComboBox::currentIndexChanged, this, apply);
    connect(labels, &QCheckBox::toggled, this, apply);
    connect(layout, &QComboBox::currentIndexChanged, this, apply);
    connect(cursors, &QCheckBox::toggled, this, apply);
    v->addLayout(form);
    v->addStretch();
    return page;
}

QWidget* PreferencesDialog::buildGeneral()
{
    auto* page = new QWidget(this);
    page->setObjectName("preferences:general");
    m_generalPage = page;
    auto* v = new QVBoxLayout(page);
    v->setContentsMargins(14, 12, 14, 12);
    v->setSpacing(8);
    v->addWidget(heading(tr("Application settings"), page));
    v->addWidget(note(tr("Preferences apply immediately and are saved automatically. Use the tabs above or the shortcuts below to change navigation and keyboard controls."), page));
    v->addStretch();
    return page;
}

void PreferencesDialog::addAction(const QString& label, const QString& about, std::function<void()> run)
{
    auto* v = static_cast<QVBoxLayout*>(m_generalPage->layout());
    auto* row = new QHBoxLayout;
    auto* b = new QPushButton(label, m_generalPage);
    b->setObjectName(QStringLiteral("preferences:action:") + label);
    b->setMinimumWidth(180);
    connect(b, &QPushButton::clicked, this, [run = std::move(run)] { run(); });
    row->addWidget(b);
    row->addWidget(note(about, m_generalPage), 1);
    v->insertLayout(v->count() - 1, row);
}

void PreferencesDialog::choose(const theme::ThemeChoice& c)
{
    m_apply(c);
    themeChanged();
}

void PreferencesDialog::themeChanged()
{
    const qreal dpr = devicePixelRatioF();
    const bool dk = theme::dark();
    // The chips show each colour on the toolbar it would be on now.
    for (const theme::BodyColour& b : theme::bodyColours())
        if (auto it = m_body.find(b.id); it != m_body.end())
            it->second->setIcon(QIcon(bodyChip(b, dk, dpr)));
    for (const theme::AccentColour& a : theme::accentColours())
        if (auto it = m_accent.find(a.id); it != m_accent.end())
            it->second->setIcon(QIcon(accentChip(dk ? a.dark : a.light, dpr)));
    int i = 0;
    for (const theme::ThemePreset& pr : theme::themePresets()) {
        if (m_presets.count(i))
            m_presets[i]->setIcon(QIcon(presetChip(pr, dpr)));
        ++i;
    }
    for (QLabel* l : findChildren<QLabel*>())
        if (l->property("dim").toBool()) {
            QPalette pal = l->palette();
            pal.setColor(QPalette::WindowText, theme::pal().textDim);
            l->setPalette(pal);
        }
    markSwatches();
    if (m_preview)
        m_preview->update();
}

void PreferencesDialog::markSwatches()
{
    const theme::ThemeChoice& c = theme::currentTheme();
    for (auto& [id, b] : m_mode)
        b->setChecked((id == QLatin1String("dark")) == theme::dark());
    const QColor part = theme::partColourOverride(c.body);
    if (auto* button = findChild<QPushButton*>("theme:part_colour"))
        button->setIcon(QIcon(accentChip(theme::pal().modelBody, devicePixelRatioF())));
    if (auto* hex = findChild<QLineEdit*>("theme:part_hex")) {
        const QSignalBlocker quiet(hex);
        hex->setText(theme::pal().modelBody.name().toUpper());
    }
    for (auto& [id, b] : m_body)
        b->setChecked(!part.isValid() && id == c.body);
    for (auto& [id, b] : m_accent)
        b->setChecked(c.usage == QLatin1String("one") && id == c.accent);
    for (auto& [id, b] : m_usage)
        b->setChecked(id == c.usage);
    int i = 0;
    for (const theme::ThemePreset& pr : theme::themePresets()) {
        if (m_presets.count(i))
            m_presets[i]->setChecked(c == theme::presetChoice(pr.id));
        ++i;
    }
    if (m_summary) {
        QString body, accent, profile;
        for (const auto& pr : theme::themePresets())
            if (pr.id == c.profile) profile = pr.name;
        for (const theme::BodyColour& b : theme::bodyColours())
            if (b.id == c.body)
                body = b.name;
        if (part.isValid())
            body = part == theme::cream ? tr("Cream") : part.name().toUpper();
        for (const theme::AccentColour& a : theme::accentColours())
            if (a.id == c.accent)
                accent = a.name;
        const QString use = c.usage == QLatin1String("cad") ? tr("CAD blue and amber accents")
                            : c.usage == QLatin1String("kind") ? tr("colour by kind of tool")
                            : c.usage == QLatin1String("does") ? tr("colour by what it does")
                                                               : tr("%1 accent").arg(accent);
        m_summary->setText(tr("%1 | %2 | %3 bodies | %4").arg(profile, theme::dark() ? tr("Dark") : tr("Light"), body, use));
    }
}

} // namespace cc::ui
