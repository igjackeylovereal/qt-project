#ifndef UISTYLE_H_
#define UISTYLE_H_

#include <QApplication>
#include <QListWidget>

namespace UiStyle {
void Apply(QApplication& app);
// Paint avatars without changing item text used by the existing business slots.
void SetAvatarDelegate(QListWidget* list);
}

#endif  // UISTYLE_H_
