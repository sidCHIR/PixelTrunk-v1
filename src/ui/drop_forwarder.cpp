#include "ui/drop_forwarder.hpp"
#include "platform/windows_platform.hpp"

#include <QDragEnterEvent>
#include <QDropEvent>
#include <QMimeData>
#include <QStyle>
#include <QUrl>
#include <QWidget>

namespace iao::ui {

DropForwarder* DropForwarder::install(QWidget* target, Handler handler) { return new DropForwarder(target, std::move(handler)); }

DropForwarder::DropForwarder(QWidget* target, Handler handler) : QObject(target), target_(target), handler_(std::move(handler)) {
    target_->setAcceptDrops(true);
    target_->installEventFilter(this);
}

bool DropForwarder::eventFilter(QObject* watched, QEvent* event) {
    if (watched != target_) return false;
    auto setHot = [this](bool on) {
        target_->setProperty("dropHot", on);
        target_->style()->unpolish(target_);
        target_->style()->polish(target_);
    };
    switch (event->type()) {
        case QEvent::DragEnter: {
            auto* e = static_cast<QDragEnterEvent*>(event);
            if (e->mimeData()->hasUrls()) {
                e->acceptProposedAction();
                setHot(true);
                return true;
            }
            return false;
        }
        case QEvent::DragMove:
            static_cast<QDragMoveEvent*>(event)->acceptProposedAction();
            return true;
        case QEvent::DragLeave:
            setHot(false);
            return true;
        case QEvent::Drop: {
            auto* e = static_cast<QDropEvent*>(event);
            setHot(false);
            std::vector<std::wstring> paths;
            for (const QUrl& u : e->mimeData()->urls())
                if (u.isLocalFile()) paths.push_back(platform::normalizeSeparators(u.toLocalFile().toStdWString()));
            if (paths.empty()) return false;
            e->setDropAction(Qt::CopyAction);
            e->accept();
            if (handler_) handler_(paths);
            return true;
        }
        default:
            return false;
    }
}

}  // namespace iao::ui
