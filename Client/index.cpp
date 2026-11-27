#include "index.h"
#include "ui_index.h"
#include "client.h"

Index::Index(QWidget* parent)
    : QWidget(parent)
    , ui_(new Ui::Index) {
  ui_->setupUi(this);
  const QString name = Client::GetInstance().str_login_name_;
  ui_->accountLabel->setText(name);
  ui_->selfAvatar->setText(name.isEmpty() ? QStringLiteral("聊") : name.left(1));
  ui_->selfAvatar->setToolTip(name);
} 

Index::~Index() {
  delete ui_;
}

Friend* Index::GetFriend() {
  return ui_->friendPage;
}

File* Index::GetFile() {
  return ui_->filePage;
}

Index& Index::GetInstance() {
  static Index instance;
  return instance;
}

void Index::on_friend_PB_clicked() {
  ui_->stackedWidget->setCurrentIndex(0);
}

void Index::on_file_PB_clicked() {
  ui_->stackedWidget->setCurrentIndex(1);
}
