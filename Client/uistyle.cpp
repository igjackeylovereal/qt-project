#include "uistyle.h"

#include <QFile>
#include <QPainter>
#include <QStyledItemDelegate>

namespace {
class AvatarDelegate : public QStyledItemDelegate {
 public:
  explicit AvatarDelegate(QObject* parent) : QStyledItemDelegate(parent) {}

  QSize sizeHint(const QStyleOptionViewItem&, const QModelIndex&) const override {
    return QSize(230, 74);
  }

  void paint(QPainter* painter, const QStyleOptionViewItem& option,
             const QModelIndex& index) const override {
    painter->save();
    painter->setClipRect(option.rect);
    const bool selected = option.state & QStyle::State_Selected;
    const bool hovered = option.state & QStyle::State_MouseOver;
    painter->fillRect(option.rect, selected ? QColor("#e0ebfc")
                                            : hovered ? QColor("#e7edf6")
                                                      : QColor("#f0f2f6"));
    const QString name = index.data(Qt::DisplayRole).toString();
    const QRect avatar(option.rect.left() + 16, option.rect.center().y() - 21, 42, 42);
    painter->setRenderHint(QPainter::Antialiasing);
    painter->setPen(Qt::NoPen);
    painter->setBrush(QColor("#dce7f9"));
    painter->drawRoundedRect(avatar, 9, 9);
    painter->setPen(QColor("#3278ed"));
    QFont font = option.font;
    font.setPixelSize(18);
    painter->setFont(font);
    painter->drawText(avatar, Qt::AlignCenter, name.left(1));
    const QRect text(avatar.right() + 13, option.rect.top() + 15,
                     qMax(0, option.rect.width() - 86), 23);
    font.setPixelSize(14);
    painter->setFont(font);
    painter->setPen(QColor("#252b36"));
    painter->drawText(text, Qt::AlignVCenter | Qt::AlignLeft,
                      painter->fontMetrics().elidedText(name, Qt::ElideRight, text.width()));
    font.setPixelSize(12);
    painter->setFont(font);
    painter->setPen(QColor("#7c8593"));
    painter->drawText(text.translated(0, 23), Qt::AlignVCenter | Qt::AlignLeft,
                      QStringLiteral("点击查看好友"));
    if (option.state & QStyle::State_HasFocus) {
      painter->setBrush(Qt::NoBrush);
      painter->setPen(QColor("#3278ed"));
      painter->drawRect(option.rect.adjusted(1, 1, -2, -2));
    }
    painter->restore();
  }
};
}

void UiStyle::Apply(QApplication& app) {
  app.setStyle(QStringLiteral("Fusion"));
  QFont font(QStringLiteral("Microsoft YaHei UI"));
  font.setPixelSize(14);
  app.setFont(font);
  QFile stylesheet(QStringLiteral(":/theme/blue.qss"));
  if (stylesheet.open(QIODevice::ReadOnly)) {
    app.setStyleSheet(QString::fromUtf8(stylesheet.readAll()));
  }
}

void UiStyle::SetAvatarDelegate(QListWidget* list) {
  list->setItemDelegate(new AvatarDelegate(list));
  list->setMouseTracking(true);
  list->setUniformItemSizes(true);
}
