#pragma once

#include <QObject>

#include <functional>
#include <string>
#include <vector>

class QWidget;

namespace iao::ui {

// Lets any widget (a sidebar entry, the tray button…) accept files dragged from the asset grid, the floating
// browser or Explorer, and highlights it while something hovers over it.
class DropForwarder : public QObject {
    Q_OBJECT
public:
    using Handler = std::function<void(const std::vector<std::wstring>& paths)>;
    static DropForwarder* install(QWidget* target, Handler handler);
    DropForwarder(QWidget* target, Handler handler);

protected:
    bool eventFilter(QObject* watched, QEvent* event) override;

private:
    QWidget* target_ = nullptr;
    Handler handler_;
};

}  // namespace iao::ui
