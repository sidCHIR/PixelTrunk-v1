#pragma once

#include <QLayout>
#include <QRect>
#include <QStyle>

#include <vector>

namespace iao::ui {

class FlowLayout : public QLayout {
public:
    explicit FlowLayout(QWidget* parent = nullptr, int margin = 0, int h_spacing = 5, int v_spacing = 5);
    ~FlowLayout() override;

    void addItem(QLayoutItem* item) override;
    int horizontalSpacing() const;
    int verticalSpacing() const;
    Qt::Orientations expandingDirections() const override;
    bool hasHeightForWidth() const override;
    int heightForWidth(int width) const override;
    int count() const override;
    QLayoutItem* itemAt(int index) const override;
    QSize minimumSize() const override;
    void setGeometry(const QRect& rect) override;
    QSize sizeHint() const override;
    QLayoutItem* takeAt(int index) override;

private:
    int doLayout(const QRect& rect, bool test_only) const;
    int smartSpacing(QStyle::PixelMetric pm) const;

    std::vector<QLayoutItem*> items_;
    int h_space_ = 5;
    int v_space_ = 5;
};

}  // namespace iao::ui
