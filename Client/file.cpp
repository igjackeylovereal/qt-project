#include "client.h"
#include "file.h"
#include "ui_file.h"
#include "uploader.h"

#include <QFileDialog>
#include <QInputDialog>
#include <QMessageBox>
#include <QProgressBar>
#include <QLabel>
#include <QFileInfo>
#include <QDir>
#include <QPushButton>
#include <QHBoxLayout>

File::File(QWidget* parent)
    : QWidget(parent)
    , ui_(new Ui::File) {
  ui_->setupUi(this);
  upload_status_ = new QLabel(QStringLiteral("上传支持秒传与断点续传 · 同账号内容复用"), this);
  upload_status_->setWordWrap(true);
  upload_status_->setMinimumHeight(44);
  upload_progress_ = new QProgressBar(this);
  upload_progress_->setRange(0, 1000);
  upload_progress_->setValue(0);
  ui_->fileBodyLayout->insertWidget(0, upload_status_);
  ui_->fileBodyLayout->insertWidget(1, upload_progress_);
  uploader_ = new Uploader(this);
  auto* controls = new QHBoxLayout;
  pause_upload_ = new QPushButton(QStringLiteral("暂停"), this);
  resume_upload_ = new QPushButton(QStringLiteral("恢复上传"), this);
  cancel_upload_ = new QPushButton(QStringLiteral("取消任务"), this);
  controls->addWidget(pause_upload_); controls->addWidget(resume_upload_);
  controls->addWidget(cancel_upload_); controls->addStretch();
  ui_->fileBodyLayout->insertLayout(2, controls);
  pause_upload_->setEnabled(false);
  resume_upload_->setEnabled(false);
  cancel_upload_->setEnabled(false);
  connect(pause_upload_, &QPushButton::clicked, uploader_, &Uploader::Pause);
  connect(resume_upload_, &QPushButton::clicked, this, [this] {
    if (Client::GetInstance().socket_.state() != QAbstractSocket::ConnectedState) {
      UploadErrorBox(QStringLiteral("请先重新登录再恢复")); return;
    }
    speed_base_ = 0; upload_clock_.start(); uploader_->Resume();
  });
  connect(cancel_upload_, &QPushButton::clicked, this, [this] {
    if (Client::GetInstance().socket_.state() != QAbstractSocket::ConnectedState) {
      UploadErrorBox(QStringLiteral("请先重新登录再取消服务端任务")); return;
    }
    if (QMessageBox::question(this, QStringLiteral("取消上传"), QStringLiteral("删除本任务的未完成数据？已完成文件不会被删除。")) == QMessageBox::Yes)
      uploader_->Cancel();
  });
  connect(uploader_, &Uploader::UploadPdu, &Client::GetInstance(), &Client::SendMsg);
  connect(uploader_, &Uploader::Status, this, [this](const QString& text, qint64 done, qint64 total) {
    if (text.startsWith(QStringLiteral("已恢复"))) speed_base_ = done;
    bool calculating = text.startsWith(QStringLiteral("正在计算")) || text.startsWith(QStringLiteral("正在查询")) || text.contains(QStringLiteral("正在校验"));
    upload_progress_->setRange(0, calculating ? 0 : 1000);
    upload_progress_->setValue(total ? int(double(done) / total * 1000) : (text.contains(QStringLiteral("完成")) ? 1000 : 0));
    double seconds = qMax(qint64(1), upload_clock_.elapsed()) / 1000.0;
    upload_status_->setText(QStringLiteral("%1\n%2 / %3 MiB · 平均 %4 MiB/s")
      .arg(text).arg(done / 1048576.0, 0, 'f', 2).arg(total / 1048576.0, 0, 'f', 2)
      .arg(text.startsWith(QStringLiteral("正在上传")) ? qMax(qint64(0), done - speed_base_) / seconds / 1048576.0 : 0.0, 0, 'f', 2));
    ui_->upload_PB->setEnabled(!uploader_->active());
    pause_upload_->setEnabled(uploader_->active() && !text.contains(QStringLiteral("正在校验")));
    resume_upload_->setEnabled(!uploader_->active() && uploader_->HasPending());
    cancel_upload_->setEnabled(uploader_->HasPending() && !text.contains(QStringLiteral("正在校验")));
  });
  connect(uploader_, &Uploader::Completed, this, [this](bool) { FlushFile(); });
  connect(uploader_, &Uploader::ErrorMsg, this, &File::UploadErrorBox);
  connect(&Client::GetInstance().socket_, &QTcpSocket::disconnected, uploader_, &Uploader::Disconnected);
  connect(uploader_, &Uploader::ResetConnection, this, [] { Client::GetInstance().socket_.abort(); });
  ConfigureUser();
}

void File::ConfigureUser() {
  str_user_path_ = QString("%1/%2")
                       .arg(Client::GetInstance().str_root_path_)
                       .arg(Client::GetInstance().str_login_name_);
  str_cur_path_ = str_user_path_;
  upload_progress_->setRange(0, 1000); upload_progress_->setValue(0);
  auto& client = Client::GetInstance();
  uploader_->SetContext(client.str_ip_ + ':' + QString::number(client.us_port_) + '/' + client.str_login_name_);
  resume_upload_->setEnabled(uploader_->HasPending());
  cancel_upload_->setEnabled(uploader_->HasPending());
  upload_status_->setText(uploader_->HasPending() ? QStringLiteral("发现未完成任务，点击恢复上传（将重新核对SHA-256）") : QStringLiteral("上传支持秒传与断点续传"));
  FlushFile();
}

File::~File() {
  delete ui_;
  foreach (FileInfo* file_info, file_info_list_) {
    delete file_info;
  }
  file_info_list_.clear();
}

void File::FlushFile() {
  Pdu* pdu = MakePdu(str_cur_path_.toStdString().size() + 1);
  pdu->type = kFlushFileRequest;
  memcpy(pdu->msg, str_cur_path_.toStdString().c_str(),
         str_cur_path_.toStdString().size());
  Client::GetInstance().SendMsg(pdu);
}

void File::UpdateFileList(QList<FileInfo*> file_info_list) {
  // Show user-relative navigation without exposing the server's local root path.
  QString relative_path = str_cur_path_.mid(str_user_path_.size());
  if (relative_path.startsWith('/')) {
    relative_path.remove(0, 1);
  }
  const QString display_path = QStringLiteral("我的文件 /%1").arg(relative_path);
  ui_->pathLabel->setText(ui_->pathLabel->fontMetrics().elidedText(
      display_path, Qt::ElideMiddle, 230));
  ui_->pathLabel->setToolTip(display_path);
  ui_->fileCountLabel->setText(QStringLiteral("%1 个项目").arg(file_info_list.size()));
  foreach (FileInfo* file_info, file_info_list_) {
    delete file_info;
  }
  file_info_list_.clear();
  file_info_list_ = file_info_list;

  ui_->listWidget->clear();
  foreach (FileInfo* file_info, file_info_list) {
    QListWidgetItem* item = new QListWidgetItem;
    if (file_info->file_type == 0) {
      item->setIcon(QIcon(QPixmap(":/dir.png")));
    } else {
      item->setIcon(QIcon(QPixmap(":/file.png")));
    }
    item->setText(file_info->name);
    ui_->listWidget->addItem(item);
  }
}

void File::UploadFile() {
  if (Client::GetInstance().socket_.state() != QAbstractSocket::ConnectedState) {
    UploadErrorBox(QStringLiteral("未连接服务器，请重新登录")); return;
  }
  upload_clock_.start();
  speed_base_ = 0;
  QString relative = QDir(str_user_path_).relativeFilePath(str_cur_path_);
  // 服务端根据已登录用户计算真实根目录，不接受客户端提供的绝对文件路径。
  uploader_->Start(str_upload_file_path_, relative);
}

void File::HandleUploadResponse(Pdu* pdu) { uploader_->HandleResponse(pdu); }

void File::UploadErrorBox(const QString& msg) {
  QMessageBox::information(this, "提示", msg);
}

void File::on_mkdir_PB_clicked() {
  QString str_dir_name = QInputDialog::getText(this, "新建文件夹", "新建文件夹名");
  if (str_dir_name.isEmpty() || str_dir_name.toStdString().size() > 32) {
    QMessageBox::information(this, "提示", "文件夹名长度非法");
    return;
  }
  Pdu* pdu = MakePdu(str_cur_path_.toStdString().size() + 1);
  pdu->type = kMkdirRequest;
  memcpy(pdu->data, str_dir_name.toStdString().c_str(), 32);
  memcpy(pdu->msg, str_cur_path_.toStdString().c_str(),
         str_cur_path_.toStdString().size());
  Client::GetInstance().SendMsg(pdu);
}

void File::on_flush_PB_clicked() {
  FlushFile();
}

void File::on_del_PB_clicked() {
  QListWidgetItem* item = ui_->listWidget->currentItem();
  if (!item) {
    return;
  }
  int ret = QMessageBox::question(this, "删除文件",
              QString("是否确认删除文件 %1").arg(item->text()));
  if (ret != QMessageBox::Yes) {
    return;
  }
  QString str_path = QString("%1/%2").arg(str_cur_path_).arg(item->text());
  Pdu* pdu = MakePdu(str_path.toStdString().size() + 1);
  pdu->type = kDelFileRequest;
  memcpy(pdu->msg, str_path.toStdString().c_str(),
         str_path.toStdString().size());
  Client::GetInstance().SendMsg(pdu);
}

void File::on_rename_PB_clicked() {
  QListWidgetItem* item = ui_->listWidget->currentItem();
  if (!item) {
    return;
  }
  QString str_new_name = QInputDialog::getText(this, "重命名", "新文件名");
  Pdu* pdu = MakePdu(str_cur_path_.toStdString().size() + 1);
  pdu->type = kRenameFileRequest;
  memcpy(pdu->data, item->text().toStdString().c_str(), 32);
  memcpy(pdu->data + 32, str_new_name.toStdString().c_str(), 32);
  memcpy(pdu->msg, str_cur_path_.toStdString().c_str(),
         str_cur_path_.toStdString().size());
  Client::GetInstance().SendMsg(pdu);
}

void File::on_listWidget_itemDoubleClicked(QListWidgetItem* item) {
  foreach (FileInfo* file_info, file_info_list_) {
    if (file_info->name == item->text() && file_info->file_type != 0) {
      return;
    }
  }
  str_cur_path_ = QString("%1/%2").arg(str_cur_path_).arg(item->text());
  FlushFile();
}

void File::on_return_PB_clicked() {
  if (str_cur_path_ == str_user_path_) {
    return;
  }
  int index = str_cur_path_.lastIndexOf('/');
  str_cur_path_.remove(index, str_cur_path_.size() - index);
  FlushFile();
}

void File::on_upload_PB_clicked() {
  if (uploader_->active()) return;
  str_upload_file_path_ = QFileDialog::getOpenFileName(this, QStringLiteral("选择上传文件"));
  if (str_upload_file_path_.isEmpty()) return;
  if (QFileInfo(str_upload_file_path_).fileName().toUtf8().size() > 31) {
    UploadErrorBox(QStringLiteral("当前文件列表协议限制文件名最多31字节 UTF-8，请缩短文件名")); return;
  }
  UploadFile();
}
