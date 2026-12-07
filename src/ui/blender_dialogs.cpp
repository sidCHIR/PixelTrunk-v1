#include "ui/blender_dialogs.hpp"

#include "ui/icons.hpp"
#include "ui/prompt_dialogs.hpp"

#include <QApplication>
#include <QCheckBox>
#include <QClipboard>
#include <QComboBox>
#include <QDesktopServices>
#include <QDir>
#include <QFileDialog>
#include <QFileInfo>
#include <QFrame>
#include <QGridLayout>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QLabel>
#include <QLocale>
#include <QPointer>
#include <QPushButton>
#include <QSettings>
#include <QThread>
#include <QTreeWidget>
#include <QUrl>
#include <QVBoxLayout>

namespace iao::ui {

namespace {
QLabel* sectionTitle(const QString& text, QWidget* parent) {
    auto* l = new QLabel(text, parent);
    l->setProperty("role", QStringLiteral("section-title"));
    return l;
}

QLabel* helpLine(const QString& text, QWidget* parent) {
    auto* l = new QLabel(text, parent);
    l->setProperty("role", QStringLiteral("muted"));
    l->setWordWrap(true);
    l->setContentsMargins(26, 0, 0, 0);  // under the checkbox text, not under the box
    return l;
}

QString nativeShort(const std::wstring& p) {
    const QString s = QDir::toNativeSeparators(QString::fromStdWString(p));
    return s.size() > 64 ? QStringLiteral("…") + s.right(62) : s;
}
}  // namespace

QString BlenderUnrealDialog::savedBlenderPath() { return QSettings().value(QStringLiteral("blender/exe")).toString(); }
void BlenderUnrealDialog::saveBlenderPath(const QString& exe) { QSettings().setValue(QStringLiteral("blender/exe"), exe); }

BlenderUnrealDialog::BlenderUnrealDialog(int blend_count, const std::vector<EngineLink>& unreal_links, const std::wstring& workspace_exports,
                                         const ThemeTokens& tokens, QWidget* parent)
    : QDialog(parent), tokens_(tokens), links_(unreal_links), workspace_exports_(workspace_exports) {
    setWindowTitle(QStringLiteral("Convert for Unreal Engine"));
    setProperty("chromeTitle", false);
    setModal(true);

    auto* root = new QVBoxLayout(this);
    root->setContentsMargins(24, 20, 24, 20);
    root->setSpacing(0);
    root->setSizeConstraint(QLayout::SetFixedSize);  // the window follows its content (wrapped text, Blender status)
    constexpr int kContent = 480;                    // 560 minus the card margins: wrapped labels get a fixed width

    // Headline
    {
        auto* top = new QHBoxLayout();
        top->setSpacing(14);
        top->addWidget(makeIconBadge(QStringLiteral("export"), tokens_.accent, tokens_, this), 0, Qt::AlignTop);
        auto* col = new QVBoxLayout();
        col->setSpacing(4);
        auto* h = new QLabel(blend_count == 1 ? QStringLiteral("Convert this .blend for Unreal Engine")
                                              : QStringLiteral("Convert %1 .blend files for Unreal Engine").arg(blend_count),
                             this);
        h->setObjectName(QStringLiteral("PromptHeadline"));
        auto* sub = new QLabel(QStringLiteral("Unreal can't open .blend files. PixelTrunk uses your Blender to export FBX that imports at the "
                                              "right size, with smoothing, collision, rigs and textures."),
                               this);
        sub->setProperty("role", QStringLiteral("secondary"));
        sub->setWordWrap(true);
        sub->setFixedWidth(kContent - 52);
        h->setFixedWidth(kContent - 52);
        col->addWidget(h);
        col->addWidget(sub);
        top->addLayout(col, 1);
        root->addLayout(top);
    }
    root->addSpacing(20);

    // Blender
    root->addWidget(sectionTitle(QStringLiteral("Blender"), this));
    root->addSpacing(6);
    {
        auto* card = new QFrame(this);
        card->setObjectName(QStringLiteral("Card"));
        card->setFixedWidth(kContent);
        auto* h = new QHBoxLayout(card);
        h->setContentsMargins(12, 10, 10, 10);
        h->setSpacing(12);
        blender_badge_ = new QLabel(card);
        blender_badge_->setFixedSize(30, 30);
        blender_badge_->setAlignment(Qt::AlignCenter);
        auto* col = new QVBoxLayout();
        col->setSpacing(2);
        blender_title_ = new QLabel(card);
        blender_title_->setStyleSheet(QStringLiteral("font-weight: 600;"));
        blender_detail_ = new QLabel(card);
        blender_detail_->setProperty("role", QStringLiteral("muted"));
        blender_detail_->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
        col->addWidget(blender_title_);
        col->addWidget(blender_detail_);
        blender_get_ = new QPushButton(QStringLiteral("Get Blender"), card);
        blender_get_->setToolTip(QStringLiteral("blender.org: free and open source. PixelTrunk finds it automatically once installed."));
        blender_change_ = new QPushButton(QStringLiteral("Change…"), card);
        blender_get_->setAutoDefault(false);  // Enter means Convert, never these
        blender_change_->setAutoDefault(false);
        h->addWidget(blender_badge_, 0, Qt::AlignTop);
        h->addLayout(col, 1);
        h->addWidget(blender_get_);
        h->addWidget(blender_change_);
        root->addWidget(card);
        connect(blender_get_, &QPushButton::clicked, this, []() { QDesktopServices::openUrl(QUrl(QStringLiteral("https://www.blender.org/download/"))); });
        connect(blender_change_, &QPushButton::clicked, this, &BlenderUnrealDialog::chooseBlender);
    }
    root->addSpacing(18);

    // Destination
    root->addWidget(sectionTitle(QStringLiteral("Put the FBX files"), this));
    root->addSpacing(6);
    dest_ = new QComboBox(this);
    dest_->setMinimumHeight(36);
    dest_->setFixedWidth(kContent);
    for (const auto& l : links_) {
        dest_->addItem(renderIcon(QStringLiteral("export"), 14, tokens_.accent),
                       QStringLiteral("Into %1 (Unreal) › %2").arg(QString::fromStdString(l.name.empty() ? std::string("Unreal project") : l.name),
                                                                    QString::fromStdWString(l.import_subdir).replace(QLatin1Char('\\'), QLatin1Char('/'))));
    }
    dest_->addItem(renderIcon(QStringLiteral("workspace"), 14, tokens_.text_secondary),
                   QStringLiteral("Workspace › %1").arg(QFileInfo(QString::fromStdWString(workspace_exports_)).fileName()));
    dest_->addItem(renderIcon(QStringLiteral("folder"), 14, tokens_.text_secondary), QStringLiteral("Choose a folder…"));
    root->addWidget(dest_);
    dest_help_ = new QLabel(this);
    dest_help_->setProperty("role", QStringLiteral("muted"));
    dest_help_->setWordWrap(true);
    dest_help_->setFixedWidth(kContent);
    root->addSpacing(5);
    root->addWidget(dest_help_);
    connect(dest_, &QComboBox::activated, this, [this](int i) {
        if (i == dest_->count() - 1 && !pickCustomFolder() && custom_folder_.empty()) dest_->setCurrentIndex(0);
        syncDestinationHelp();
        syncConvertButton();
    });
    syncDestinationHelp();
    root->addSpacing(18);

    // Options
    root->addWidget(sectionTitle(QStringLiteral("Options"), this));
    root->addSpacing(8);
    QSettings s;
    auto* grid = new QGridLayout();
    grid->setHorizontalSpacing(16);
    grid->setVerticalSpacing(10);
    int cell = 0;
    auto option = [&](QCheckBox*& box, const QString& key, bool def, const QString& label, const QString& hint, const QString& tip) {
        auto* w = new QWidget(this);
        w->setFixedWidth((kContent - 16) / 2);
        auto* v = new QVBoxLayout(w);
        v->setContentsMargins(0, 0, 0, 0);
        v->setSpacing(1);
        box = new QCheckBox(label, w);
        box->setChecked(s.value(QStringLiteral("blender_unreal/") + key, def).toBool());
        box->setToolTip(tip);
        auto* h = helpLine(hint, w);
        h->setToolTip(tip);
        v->addWidget(box);
        v->addWidget(h);
        grid->addWidget(w, cell / 2, cell % 2);
        ++cell;
    };
    option(per_object_, QStringLiteral("per_object"), true, QStringLiteral("One mesh per object"), QStringLiteral("Pivot at each object's origin"),
           QStringLiteral("Each object becomes its own asset with its pivot at its origin, so kit pieces snap together. Off: the whole file as one mesh."));
    option(prefixes_, QStringLiteral("prefixes"), true, QStringLiteral("Unreal names"), QStringLiteral("SM_Crate, SK_Hero"),
           QStringLiteral("SM_ for static meshes, SK_ for skeletal meshes; spaces and dots become underscores."));
    option(modifiers_, QStringLiteral("modifiers"), true, QStringLiteral("Apply modifiers"), QStringLiteral("Mirror, bevel, subdivision …"),
           QStringLiteral("Modifiers are baked into the mesh; Unreal can't evaluate them."));
    option(triangulate_, QStringLiteral("triangulate"), true, QStringLiteral("Triangulate like Blender"), QStringLiteral("Same shading as in Blender"),
           QStringLiteral("Blender splits quads and n-gons, so Unreal gets exactly the shading you see in Blender."));
    option(animations_, QStringLiteral("animations"), true, QStringLiteral("Animations"), QStringLiteral("Every action of a rig"),
           QStringLiteral("For rigged characters, every action comes in as its own animation."));
    option(textures_, QStringLiteral("textures"), true, QStringLiteral("Embed textures"), QStringLiteral("Materials arrive textured"),
           QStringLiteral("Textures are packed into the FBX; Unreal creates the textures and materials on import."));
    root->addLayout(grid);
    root->addSpacing(14);
    auto* always = new QLabel(QStringLiteral("Always: metres become centimetres at scale 1, smoothing groups are added, UCX_ collision goes with its mesh, "
                                             "rigs get no leaf bones or extra root bone."),
                              this);
    always->setFixedWidth(kContent);
    always->setProperty("role", QStringLiteral("muted"));
    always->setWordWrap(true);
    root->addWidget(always);
    root->addSpacing(18);

    auto* btns = new QHBoxLayout();
    btns->setSpacing(8);
    btns->addStretch(1);
    auto* cancel = new QPushButton(QStringLiteral("Cancel"), this);
    cancel->setMinimumWidth(88);
    convert_ = new QPushButton(blend_count == 1 ? QStringLiteral("Convert") : QStringLiteral("Convert %1 files").arg(blend_count), this);
    convert_->setProperty("variant", QStringLiteral("primary"));
    convert_->setMinimumWidth(120);
    convert_->setDefault(true);
    cancel->setAutoDefault(false);
    btns->addWidget(cancel);
    btns->addWidget(convert_);
    root->addLayout(btns);
    connect(cancel, &QPushButton::clicked, this, &QDialog::reject);
    connect(convert_, &QPushButton::clicked, this, [this]() {
        if (dest_->currentIndex() == dest_->count() - 1 && custom_folder_.empty() && !pickCustomFolder()) return;
        QSettings st;
        st.setValue(QStringLiteral("blender_unreal/per_object"), per_object_->isChecked());
        st.setValue(QStringLiteral("blender_unreal/prefixes"), prefixes_->isChecked());
        st.setValue(QStringLiteral("blender_unreal/modifiers"), modifiers_->isChecked());
        st.setValue(QStringLiteral("blender_unreal/triangulate"), triangulate_->isChecked());
        st.setValue(QStringLiteral("blender_unreal/animations"), animations_->isChecked());
        st.setValue(QStringLiteral("blender_unreal/textures"), textures_->isChecked());
        saveBlenderPath(QString::fromStdWString(blender_exe_));
        accept();
    });

    // Find Blender: the one chosen last time, else the newest install on this computer.
    const QString saved = savedBlenderPath();
    if (!saved.isEmpty() && QFileInfo::exists(saved)) {
        probe(saved, QStringLiteral("chosen earlier"));
    } else if (const auto found = findBlenderInstalls(); !found.empty()) {
        probe(QString::fromStdWString(found.front().exe), QString::fromStdString(found.front().where));
    } else {
        setBlender({}, {}, {});
    }
}

void BlenderUnrealDialog::setBlender(const QString& exe, const QString& version, const QString& where) {
    blender_exe_ = exe.toStdWString();
    const bool found = !exe.isEmpty();
    blender_ok_ = found && !version.isEmpty() && blenderVersionSupported(version.toStdString());
    QString badge_icon = QStringLiteral("check"), colour = tokens_.accent;
    if (!found) {
        blender_title_->setText(QStringLiteral("Blender isn't installed"));
        blender_detail_->setText(QStringLiteral("It's free from blender.org; PixelTrunk finds it once installed."));
        badge_icon = QStringLiteral("warning");
        colour = tokens_.source_fg;
    } else if (version.isEmpty()) {
        blender_title_->setText(QStringLiteral("That program didn't answer like Blender"));
        blender_detail_->setText(QDir::toNativeSeparators(exe));
        badge_icon = QStringLiteral("warning");
        colour = tokens_.danger;
    } else if (!blender_ok_) {
        blender_title_->setText(QStringLiteral("Blender %1 is too old").arg(version));
        blender_detail_->setText(QStringLiteral("The export needs Blender 2.80 or newer."));
        badge_icon = QStringLiteral("warning");
        colour = tokens_.source_fg;
    } else {
        blender_title_->setText(QStringLiteral("Blender %1").arg(version));
        const QString path = QDir::toNativeSeparators(exe);
        blender_detail_->setText(where.isEmpty() ? path : where + QStringLiteral(" · ") + path);
        blender_detail_->setToolTip(path);
    }
    QColor bg(colour);
    bg.setAlpha(36);
    blender_badge_->setStyleSheet(QStringLiteral("background-color: %1; border-radius: 9px;").arg(bg.name(QColor::HexArgb)));
    blender_badge_->setPixmap(renderIconPixmap(badge_icon, 15, colour));
    blender_get_->setVisible(!blender_ok_);
    blender_change_->setText(found ? QStringLiteral("Change…") : QStringLiteral("Locate…"));
    syncConvertButton();
}

void BlenderUnrealDialog::probe(const QString& exe, const QString& where) {
    blender_exe_ = exe.toStdWString();
    blender_ok_ = false;
    blender_title_->setText(QStringLiteral("Checking Blender…"));
    blender_detail_->setText(QDir::toNativeSeparators(exe));
    blender_badge_->setPixmap(renderIconPixmap(QStringLiteral("pulse"), 15, tokens_.text_muted));
    blender_get_->setVisible(false);
    syncConvertButton();
    const quint64 ticket = ++probe_ticket_;
    QPointer<BlenderUnrealDialog> self(this);
    QThread* t = QThread::create([self, ticket, exe, where]() {
        const auto v = probeBlenderVersion(exe.toStdWString());
        QMetaObject::invokeMethod(qApp, [self, ticket, exe, where, v]() {
            if (!self || ticket != self->probe_ticket_) return;
            self->setBlender(exe, v ? QString::fromStdString(*v) : QString(), where);
        }, Qt::QueuedConnection);
    });
    connect(t, &QThread::finished, t, &QObject::deleteLater);
    t->start();
}

void BlenderUnrealDialog::chooseBlender() {
#ifdef _WIN32
    const QString filter = QStringLiteral("Blender (blender.exe);;Programs (*.exe)");
#else
    const QString filter = QStringLiteral("Blender (blender*);;All files (*)");
#endif
    const QString start = blender_exe_.empty() ? QString() : QFileInfo(QString::fromStdWString(blender_exe_)).absolutePath();
    const QString f = QFileDialog::getOpenFileName(this, QStringLiteral("Where is Blender?"), start, filter);
    if (!f.isEmpty()) probe(f, QStringLiteral("chosen by you"));
}

bool BlenderUnrealDialog::pickCustomFolder() {
    const QString d = QFileDialog::getExistingDirectory(this, QStringLiteral("Folder for the FBX files"),
                                                        QString::fromStdWString(custom_folder_.empty() ? workspace_exports_ : custom_folder_));
    if (d.isEmpty()) return false;
    custom_folder_ = QDir::toNativeSeparators(d).toStdWString();
    syncDestinationHelp();
    return true;
}

void BlenderUnrealDialog::syncDestinationHelp() {
    const int i = dest_->currentIndex();
    if (i < static_cast<int>(links_.size())) {
        dest_help_->setText(QStringLiteral("Unreal imports them while its editor is open; the import defaults are right."));
    } else if (i == static_cast<int>(links_.size())) {
        dest_help_->setText(links_.empty() ? QStringLiteral("Link your Unreal project (Engines) to send them straight into it next time.")
                                           : QStringLiteral("Kept in this project's Workspace, ready to drag into Unreal."));
    } else {
        dest_help_->setText(custom_folder_.empty() ? QStringLiteral("Pick a folder when you convert.") : nativeShort(custom_folder_));
    }
}

void BlenderUnrealDialog::syncConvertButton() {
    if (!convert_) return;
    convert_->setEnabled(blender_ok_);
    if (blender_ok_ && isVisible()) convert_->setFocus();
}

UnrealFbxOptions BlenderUnrealDialog::options() const {
    UnrealFbxOptions o;
    o.per_object = per_object_->isChecked();
    o.prefixes = prefixes_->isChecked();
    o.apply_modifiers = modifiers_->isChecked();
    o.triangulate = triangulate_->isChecked();
    o.animations = animations_->isChecked();
    o.embed_textures = textures_->isChecked();
    return o;
}

BlenderUnrealDialog::Destination BlenderUnrealDialog::destination() const {
    Destination d;
    const int i = dest_->currentIndex();
    if (i < static_cast<int>(links_.size())) {
        d.engine = links_[static_cast<std::size_t>(i)];
    } else if (i == static_cast<int>(links_.size())) {
        d.folder = workspace_exports_;
    } else {
        d.folder = custom_folder_;
    }
    return d;
}

// ---------------------------------------------------------------------------------------------------------------------
BlendConversionReportDialog::BlendConversionReportDialog(const std::vector<BlendConversion>& results, const QString& destination_label,
                                                         const QString& open_folder, bool sent_to_engine, const ThemeTokens& tokens,
                                                         QWidget* parent)
    : QDialog(parent) {
    setWindowTitle(QStringLiteral("Converted for Unreal"));
    setProperty("chromeTitle", false);
    resize(780, 560);
    setMinimumSize(560, 380);

    int meshes = 0, failed = 0, checks = 0;
    std::string version;
    for (const auto& r : results) {
        meshes += static_cast<int>(r.outputs.size());
        failed += r.ok ? 0 : 1;
        checks += static_cast<int>(r.warnings.size());
        for (const auto& o : r.outputs) checks += static_cast<int>(o.warnings.size());
        if (version.empty()) version = r.blender_version;
    }

    auto* root = new QVBoxLayout(this);
    root->setContentsMargins(24, 20, 24, 20);
    root->setSpacing(0);
    {
        auto* top = new QHBoxLayout();
        top->setSpacing(14);
        const bool all_ok = failed == 0;
        top->addWidget(makeIconBadge(all_ok ? QStringLiteral("check") : QStringLiteral("warning"), all_ok ? tokens.accent : tokens.source_fg, tokens, this),
                       0, Qt::AlignTop);
        auto* col = new QVBoxLayout();
        col->setSpacing(4);
        QString head = meshes == 1 ? QStringLiteral("1 mesh ready for Unreal") : QStringLiteral("%1 meshes ready for Unreal").arg(meshes);
        if (failed) head += QStringLiteral(" · %1 file%2 not converted").arg(failed).arg(failed == 1 ? "" : "s");
        auto* h = new QLabel(head, this);
        h->setObjectName(QStringLiteral("PromptHeadline"));
        QString sub = (sent_to_engine ? QStringLiteral("Sending to ") : QStringLiteral("Saved in ")) + destination_label + QStringLiteral(".");
        if (checks) sub += QStringLiteral(" %1 thing%2 to check below.").arg(checks).arg(checks == 1 ? "" : "s");
        auto* s = new QLabel(sub, this);
        s->setProperty("role", QStringLiteral("secondary"));
        s->setWordWrap(true);
        col->addWidget(h);
        col->addWidget(s);
        top->addLayout(col, 1);
        root->addLayout(top);
    }
    root->addSpacing(16);

    auto* list = new QTreeWidget(this);
    list->setProperty("boxed", true);
    list->setHeaderLabels({QStringLiteral("Mesh"), QStringLiteral("Type"), QStringLiteral("Triangles"), QStringLiteral("From")});
    list->setRootIsDecorated(true);
    list->setUniformRowHeights(false);
    list->setSelectionMode(QAbstractItemView::NoSelection);
    list->setFocusPolicy(Qt::NoFocus);
    list->header()->setSectionResizeMode(0, QHeaderView::Stretch);
    list->header()->setSectionResizeMode(1, QHeaderView::Fixed);
    list->header()->setSectionResizeMode(2, QHeaderView::Fixed);
    list->header()->setSectionResizeMode(3, QHeaderView::Fixed);
    list->header()->setStretchLastSection(false);
    list->header()->resizeSection(1, 190);
    list->header()->resizeSection(2, 86);
    list->header()->resizeSection(3, 150);
    const QLocale loc;
    auto warnChild = [&](QTreeWidgetItem* parent_item, const QString& text, const QString& colour) {
        auto* w = new QTreeWidgetItem(parent_item);
        w->setText(0, text);
        w->setToolTip(0, text);
        w->setIcon(0, renderIcon(QStringLiteral("warning"), 13, colour));
        w->setForeground(0, QColor(tokens.text_secondary));
        w->setFirstColumnSpanned(true);
        return w;
    };
    for (const auto& r : results) {
        const QString from = QFileInfo(QString::fromStdWString(r.blend)).fileName();
        if (!r.ok) {
            auto* it = new QTreeWidgetItem(list);
            it->setText(0, QStringLiteral("%1 — not converted").arg(from));
            it->setIcon(0, renderIcon(QStringLiteral("warning"), 14, tokens.danger));
            it->setForeground(0, QColor(tokens.danger));
            it->setFirstColumnSpanned(true);
            auto* why = warnChild(it, QString::fromStdString(r.error), tokens.danger);
            if (!r.log_tail.empty()) why->setToolTip(0, QString::fromStdString(r.log_tail));
            it->setExpanded(true);
            continue;
        }
        for (const auto& w : r.warnings) {
            auto* it = new QTreeWidgetItem(list);
            it->setText(0, QStringLiteral("%1: %2").arg(from, QString::fromStdString(w)));
            it->setIcon(0, renderIcon(QStringLiteral("info"), 14, tokens.source_fg));
            it->setForeground(0, QColor(tokens.text_secondary));
            it->setFirstColumnSpanned(true);
        }
        for (const auto& o : r.outputs) {
            auto* it = new QTreeWidgetItem(list);
            it->setText(0, QString::fromStdString(o.name));
            it->setIcon(0, renderIcon(o.skeletal ? QStringLiteral("pulse") : QStringLiteral("grid"), 14, tokens.accent));
            QString type = o.skeletal ? QStringLiteral("Skeletal mesh") : QStringLiteral("Static mesh");
            if (!o.actions.empty()) type += QStringLiteral(" · %1 anim%2").arg(o.actions.size()).arg(o.actions.size() == 1 ? "" : "s");
            if (!o.collision.empty()) type += QStringLiteral(" · collision");
            it->setText(1, type);
            it->setText(2, loc.toString(static_cast<qulonglong>(o.triangles)));
            it->setTextAlignment(2, Qt::AlignRight | Qt::AlignVCenter);
            it->setText(3, from);
            it->setToolTip(3, QString::fromStdWString(r.blend));
            QStringList tip;
            if (!o.objects.empty()) {
                QStringList objs;
                for (const auto& n : o.objects) objs << QString::fromStdString(n);
                tip << QStringLiteral("Objects: ") + objs.join(QStringLiteral(", "));
            }
            if (!o.actions.empty()) {
                QStringList acts;
                for (const auto& n : o.actions) acts << QString::fromStdString(n);
                tip << QStringLiteral("Animations: ") + acts.join(QStringLiteral(", "));
            }
            it->setToolTip(0, tip.join(QLatin1Char('\n')));
            for (const auto& w : o.warnings) warnChild(it, QString::fromStdString(w), tokens.source_fg);
            it->setExpanded(!o.warnings.empty());
            for (int c = 1; c < 4; ++c) it->setForeground(c, QColor(tokens.text_secondary));
        }
    }
    root->addWidget(list, 1);
    root->addSpacing(10);
    auto* tip = new QLabel(sent_to_engine ? QStringLiteral("In Unreal, the FBX import window opens when you switch to the editor. For a rig, leave "
                                                           "Skeleton empty to create one, or pick the skeleton it should share.")
                                          : QStringLiteral("Drag the .fbx files into Unreal's Content Browser. For a rig, leave Skeleton empty to "
                                                           "create one, or pick the skeleton it should share."),
                           this);
    tip->setProperty("role", QStringLiteral("muted"));
    tip->setWordWrap(true);
    root->addWidget(tip);
    root->addSpacing(16);

    auto* btns = new QHBoxLayout();
    btns->setSpacing(8);
    if (!version.empty()) {
        auto* v = new QLabel(QStringLiteral("Blender %1").arg(QString::fromStdString(version)), this);
        v->setProperty("role", QStringLiteral("muted"));
        btns->addWidget(v);
    }
    btns->addStretch(1);
    if (failed) {
        auto* copy = new QPushButton(QStringLiteral("Copy details"), this);
        copy->setToolTip(QStringLiteral("The errors and Blender's last output, for a bug report"));
        QString details;
        for (const auto& r : results)
            if (!r.ok)
                details += QStringLiteral("%1\n%2\n%3\n\n").arg(QString::fromStdWString(r.blend), QString::fromStdString(r.error),
                                                              QString::fromStdString(r.log_tail));
        connect(copy, &QPushButton::clicked, this, [details]() { QApplication::clipboard()->setText(details.trimmed()); });
        btns->addWidget(copy);
    }
    if (!open_folder.isEmpty() && meshes) {
        auto* open = new QPushButton(renderIcon(QStringLiteral("folder"), 14, tokens.text_secondary), QStringLiteral("Open folder"), this);
        connect(open, &QPushButton::clicked, this, [open_folder]() { QDesktopServices::openUrl(QUrl::fromLocalFile(open_folder)); });
        btns->addWidget(open);
    }
    auto* done = new QPushButton(QStringLiteral("Done"), this);
    done->setProperty("variant", QStringLiteral("primary"));
    done->setMinimumWidth(96);
    done->setDefault(true);
    connect(done, &QPushButton::clicked, this, &QDialog::accept);
    btns->addWidget(done);
    root->addLayout(btns);
}

}  // namespace iao::ui
