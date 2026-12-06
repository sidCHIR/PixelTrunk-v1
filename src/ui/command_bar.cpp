#include "ui/command_bar.hpp"

#include "ui/icons.hpp"
#include "ui/theme.hpp"

#include <QApplication>
#include <QEvent>
#include <QGraphicsDropShadowEffect>
#include <QHBoxLayout>
#include <QKeyEvent>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QPainter>
#include <QPushButton>
#include <QStyledItemDelegate>
#include <QVBoxLayout>

#include <algorithm>

namespace iao::ui {

namespace {

constexpr int kRoleIndex = Qt::UserRole;
constexpr int kRoleDetail = Qt::UserRole + 1;
constexpr int kRoleRight = Qt::UserRole + 2;
constexpr int kRoleHeader = Qt::UserRole + 3;

// Title on the first line, a plain one-line explanation under it, the shortcut on the right.
class CommandDelegate : public QStyledItemDelegate {
public:
    using QStyledItemDelegate::QStyledItemDelegate;

    QSize sizeHint(const QStyleOptionViewItem& opt, const QModelIndex& idx) const override {
        if (idx.data(kRoleHeader).toBool()) return {opt.rect.width(), 30};
        return {opt.rect.width(), 48};
    }

    void paint(QPainter* p, const QStyleOptionViewItem& opt, const QModelIndex& idx) const override {
        p->save();
        p->setRenderHint(QPainter::Antialiasing);
        const QRect r = opt.rect.adjusted(4, 1, -4, -1);
        if (idx.data(kRoleHeader).toBool()) {
            QFont f = opt.font;
            f.setPixelSize(11);
            f.setWeight(QFont::DemiBold);
            p->setFont(f);
            p->setPen(QColor(QStringLiteral("#8A8A8A")));
            p->drawText(r.adjusted(10, 8, -10, 0), Qt::AlignLeft | Qt::AlignVCenter, idx.data(Qt::DisplayRole).toString());
            p->restore();
            return;
        }
        const bool enabled = idx.flags().testFlag(Qt::ItemIsEnabled);
        if (opt.state.testFlag(QStyle::State_Selected) && enabled) {
            p->setPen(Qt::NoPen);
            p->setBrush(QColor(QStringLiteral("#262626")));
            p->drawRoundedRect(r, 8, 8);
        }
        const QString right = idx.data(kRoleRight).toString();
        QFont mono(monoFontFamily());
        mono.setPixelSize(11);
        const int right_w = right.isEmpty() ? 0 : QFontMetrics(mono).horizontalAdvance(right) + 16;
        const QRect text_r = r.adjusted(12, 6, -12 - right_w, -6);

        QFont tf = opt.font;
        tf.setPixelSize(13);
        tf.setWeight(QFont::Medium);
        p->setFont(tf);
        p->setPen(QColor(enabled ? QStringLiteral("#EDEDED") : QStringLiteral("#666666")));
        p->drawText(text_r.adjusted(0, 0, 0, -text_r.height() / 2),
                    Qt::AlignLeft | Qt::AlignVCenter,
                    QFontMetrics(tf).elidedText(idx.data(Qt::DisplayRole).toString(), Qt::ElideRight, text_r.width()));
        QFont df = opt.font;
        df.setPixelSize(12);
        p->setFont(df);
        p->setPen(QColor(enabled ? QStringLiteral("#9A9A9A") : QStringLiteral("#555555")));
        p->drawText(text_r.adjusted(0, text_r.height() / 2, 0, 0),
                    Qt::AlignLeft | Qt::AlignVCenter,
                    QFontMetrics(df).elidedText(idx.data(kRoleDetail).toString(), Qt::ElideRight, text_r.width()));
        if (!right.isEmpty()) {
            p->setFont(mono);
            p->setPen(QColor(QStringLiteral("#9A9A9A")));
            p->drawText(QRect(r.right() - right_w - 6, r.top(), right_w, r.height()), Qt::AlignRight | Qt::AlignVCenter, right);
        }
        p->restore();
    }
};

}  // namespace

CommandBar::CommandBar(QWidget* host)
    : QFrame(host), host_(host) {
    setObjectName(QStringLiteral("CommandBar"));
    auto* shadow = new QGraphicsDropShadowEffect(this);
    shadow->setBlurRadius(36);
    shadow->setOffset(0, 12);
    shadow->setColor(QColor(0, 0, 0, 115));
    setGraphicsEffect(shadow);

    auto* row = new QHBoxLayout(this);
    row->setContentsMargins(6, 6, 6, 6);
    row->setSpacing(6);

    auto* field = new QFrame(this);
    field->setObjectName(QStringLiteral("CommandField"));
    field->setFixedHeight(40);
    auto* fl = new QHBoxLayout(field);
    fl->setContentsMargins(12, 0, 8, 0);
    fl->setSpacing(10);
    auto* icon = new QLabel(field);
    icon->setPixmap(renderIconPixmap(QStringLiteral("search"), 15, QStringLiteral("#9A9A9A")));
    fl->addWidget(icon);
    edit_ = new QLineEdit(field);
    edit_->setObjectName(QStringLiteral("CommandEdit"));
    edit_->setPlaceholderText(QStringLiteral("Search assets…   or type / for commands"));
    edit_->setAccessibleName(QStringLiteral("Search or run a command"));
    edit_->setClearButtonEnabled(true);
    fl->addWidget(edit_, 1);
    auto* kbd = new QLabel(QStringLiteral("Ctrl K"), field);
    kbd->setObjectName(QStringLiteral("Kbd"));
    fl->addWidget(kbd);
    row->addWidget(field, 1);

    commands_btn_ = new QPushButton(QStringLiteral("Commands"), this);
    commands_btn_->setObjectName(QStringLiteral("CommandGhost"));
    commands_btn_->setToolTip(QStringLiteral("Everything PixelTrunk can do, with a one-line explanation of each (or type /)"));
    commands_btn_->setCursor(Qt::PointingHandCursor);
    connect(commands_btn_, &QPushButton::clicked, this, [this]() {
        if (palette_->isVisible()) closePalette();
        else openCommands();
    });
    row->addWidget(commands_btn_);

    import_btn_ = new QPushButton(QStringLiteral("Import"), this);
    import_btn_->setObjectName(QStringLiteral("CommandImport"));
    import_btn_->setToolTip(QStringLiteral("Copy image, model, sound or font files into the folder you're viewing"));
    import_btn_->setCursor(Qt::PointingHandCursor);
    connect(import_btn_, &QPushButton::clicked, this, &CommandBar::importRequested);
    row->addWidget(import_btn_);

    palette_ = new QFrame(host_);
    palette_->setObjectName(QStringLiteral("CommandPalette"));
    auto* pshadow = new QGraphicsDropShadowEffect(palette_);
    pshadow->setBlurRadius(40);
    pshadow->setOffset(0, 14);
    pshadow->setColor(QColor(0, 0, 0, 130));
    palette_->setGraphicsEffect(pshadow);
    auto* pl = new QVBoxLayout(palette_);
    pl->setContentsMargins(8, 10, 8, 8);
    pl->setSpacing(6);
    palette_title_ = new QLabel(palette_);
    palette_title_->setContentsMargins(10, 0, 10, 0);
    pl->addWidget(palette_title_);
    list_ = new QListWidget(palette_);
    list_->setItemDelegate(new CommandDelegate(list_));
    list_->setVerticalScrollMode(QAbstractItemView::ScrollPerPixel);
    list_->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    list_->setFocusPolicy(Qt::NoFocus);
    list_->setMouseTracking(true);
    pl->addWidget(list_, 1);
    palette_->hide();
    connect(list_, &QListWidget::itemClicked, this, [this](QListWidgetItem* it) {
        list_->setCurrentItem(it);
        runSelected();
    });

    connect(edit_, &QLineEdit::textEdited, this, &CommandBar::onTextEdited);
    connect(edit_, &QLineEdit::textChanged, this, [this](const QString& t) {
        if (t.isEmpty() && !palette_->isVisible() && !last_search_.isEmpty()) {  // clear button
            last_search_.clear();
            emit searchTextChanged({});
        }
    });
    edit_->installEventFilter(this);
    host_->installEventFilter(this);
    reposition();
}

void CommandBar::setCommandProvider(std::function<std::vector<AppCommand>()> provider) { provider_ = std::move(provider); }

void CommandBar::focusSearch() {
    edit_->setFocus(Qt::ShortcutFocusReason);
    edit_->selectAll();
}

void CommandBar::setSearchText(const QString& text) {
    if (edit_->text().startsWith(QLatin1Char('/'))) return;
    if (edit_->text() != text) edit_->setText(text);
    last_search_ = text;
}

QString CommandBar::searchText() const { return last_search_; }

int CommandBar::overlayHeight() const { return sizeHint().height() + 26; }

void CommandBar::reposition() {
    if (!host_) return;
    const int w = std::min(660, host_->width() - 40);
    const int h = sizeHint().height();
    setGeometry((host_->width() - w) / 2, host_->height() - h - 18, w, h);
    raise();
    if (palette_->isVisible()) {
        const int rows_h = [this]() {
            int s = 0;
            for (int i = 0; i < list_->count(); ++i) s += list_->item(i)->data(kRoleHeader).toBool() ? 30 : 48;
            return s;
        }();
        const int ph = std::clamp(rows_h + 52, 120, std::max(160, static_cast<int>(host_->height() * 0.62)));
        palette_->setGeometry(x(), y() - ph - 8, w, ph);
        palette_->raise();
    }
}

void CommandBar::openCommands(const QString& filter) {
    if (!edit_->text().startsWith(QLatin1Char('/'))) edit_->setText(QStringLiteral("/") + filter);
    edit_->setFocus(Qt::OtherFocusReason);
    edit_->setCursorPosition(edit_->text().size());
    refreshPalette(filter);
}

void CommandBar::onTextEdited(const QString& text) {
    if (text.startsWith(QLatin1Char('/'))) {
        refreshPalette(text.mid(1));
        return;
    }
    closePalette();
    if (text != last_search_) {
        last_search_ = text;
        emit searchTextChanged(text);
    }
}

void CommandBar::refreshPalette(const QString& filter) {
    shown_ = provider_ ? provider_() : std::vector<AppCommand>{};
    const QStringList words = filter.toLower().split(QLatin1Char(' '), Qt::SkipEmptyParts);
    std::vector<int> order;
    for (int i = 0; i < static_cast<int>(shown_.size()); ++i) {
        const AppCommand& c = shown_[static_cast<std::size_t>(i)];
        const QString hay = (c.title + QLatin1Char(' ') + c.detail + QLatin1Char(' ') + c.group + QLatin1Char(' ') + c.keywords).toLower();
        if (std::all_of(words.begin(), words.end(), [&](const QString& w) { return hay.contains(w); })) order.push_back(i);
    }
    if (!words.isEmpty()) {  // titles that start with what you typed first
        std::stable_sort(order.begin(), order.end(), [&](int a, int b) {
            const bool sa = shown_[static_cast<std::size_t>(a)].title.toLower().startsWith(words.front());
            const bool sb = shown_[static_cast<std::size_t>(b)].title.toLower().startsWith(words.front());
            return sa && !sb;
        });
    }
    list_->clear();
    QString group;
    QListWidgetItem* first = nullptr;
    for (int i : order) {
        const AppCommand& c = shown_[static_cast<std::size_t>(i)];
        if (words.isEmpty() && c.group != group) {
            group = c.group;
            auto* h = new QListWidgetItem(group.toUpper(), list_);
            h->setData(kRoleHeader, true);
            h->setFlags(Qt::NoItemFlags);
        }
        QString title = c.title;
        if (c.checkable && c.checked) title += c.checked() ? QStringLiteral("  ✓") : QString();
        auto* it = new QListWidgetItem(title, list_);
        it->setData(kRoleIndex, i);
        it->setData(kRoleDetail, c.detail);
        it->setData(kRoleRight, c.shortcut.isEmpty() ? (words.isEmpty() ? QString() : c.group) : c.shortcut);
        it->setToolTip(c.detail);
        const bool en = !c.enabled || c.enabled();
        if (!en) it->setFlags(Qt::NoItemFlags);
        else if (!first) first = it;
    }
    palette_title_->setText(order.empty() ? QStringLiteral("No command matches “%1”").arg(filter)
                            : words.isEmpty() ? QStringLiteral("Commands  ·  ↑ ↓ to choose, Enter to run, Esc to close")
                                              : QStringLiteral("%1 matching").arg(order.size()));
    if (first) list_->setCurrentItem(first);
    palette_->show();
    reposition();
}

void CommandBar::closePalette() {
    palette_->hide();
    if (edit_->text().startsWith(QLatin1Char('/'))) edit_->setText(last_search_);
}

void CommandBar::runSelected() {
    QListWidgetItem* it = list_->currentItem();
    if (!it || !it->flags().testFlag(Qt::ItemIsEnabled)) return;
    const int i = it->data(kRoleIndex).toInt();
    if (i < 0 || i >= static_cast<int>(shown_.size())) return;
    const auto run = shown_[static_cast<std::size_t>(i)].run;
    closePalette();
    if (run) run();
}

bool CommandBar::eventFilter(QObject* watched, QEvent* event) {
    if (watched == host_ && (event->type() == QEvent::Resize || event->type() == QEvent::Show)) {
        reposition();
    } else if (watched == edit_ && event->type() == QEvent::KeyPress) {
        auto* ke = static_cast<QKeyEvent*>(event);
        if (palette_->isVisible()) {
            auto step = [this](int dir) {
                int r = list_->currentRow();
                for (int n = 0; n < list_->count(); ++n) {
                    r = (r + dir + list_->count()) % list_->count();
                    if (list_->item(r)->flags().testFlag(Qt::ItemIsEnabled)) {
                        list_->setCurrentRow(r);
                        return;
                    }
                }
            };
            switch (ke->key()) {
                case Qt::Key_Down: step(1); return true;
                case Qt::Key_Up: step(-1); return true;
                case Qt::Key_Return:
                case Qt::Key_Enter: runSelected(); return true;
                case Qt::Key_Escape: closePalette(); return true;
                default: break;
            }
        } else if (ke->key() == Qt::Key_Escape && !edit_->text().isEmpty()) {
            edit_->clear();
            last_search_.clear();
            emit searchTextChanged({});
            return true;
        }
    } else if (watched == edit_ && event->type() == QEvent::FocusOut) {
        // Clicking an item keeps focus in the field (the list never takes focus), so focus leaving means "close".
        if (palette_->isVisible() && !palette_->underMouse() && !commands_btn_->underMouse()) closePalette();
    }
    return QFrame::eventFilter(watched, event);
}

}  // namespace iao::ui
