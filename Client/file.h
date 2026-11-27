#ifndef FILE_H_
#define FILE_H_

#include "protocol.h"

#include <QListWidget>
#include <QWidget>
#include <QElapsedTimer>
class Uploader;
class QLabel;
class QProgressBar;
class QPushButton;

namespace Ui {
class File;
}

class File : public QWidget {
  Q_OBJECT

 public:
  QString str_user_path_;          // 用户根目录（如 ./root/zhangsan），不可回退到此之上
  QString str_cur_path_;           // 当前浏览目录，进入子目录时追加路径
  QString str_upload_file_path_;   // 用户选择要上传的本地文件完整路径
  QList<FileInfo*> file_info_list_; // 当前目录下的文件/文件夹列表（每个 FileInfo 在堆上）
  explicit File(QWidget* parent = nullptr);
  ~File();
  void FlushFile();
  void UpdateFileList(QList<FileInfo*> file_info_list);
  // 将所选文件与当前相对目录交给 Uploader，界面不直接循环读取/发送文件。
  void UploadFile();
  // Client 收到新上传协议响应后的入口；由 Uploader 驱动后续状态与分片发送。
  void HandleUploadResponse(Pdu* pdu);
  // 每次认证成功重新绑定用户目录与Uploader上下文，根据本地记录启用恢复/取消按钮。
  // 只恢复任务描述，不自动发送文件；用户点击恢复后才重新核对摘要并查询服务端进度。
  void ConfigureUser();

 public slots:
  void UploadErrorBox(const QString& msg);

 private slots:
  void on_mkdir_PB_clicked();
  void on_flush_PB_clicked();
  void on_del_PB_clicked();
  void on_rename_PB_clicked();
  void on_listWidget_itemDoubleClicked(QListWidgetItem* item);
  void on_return_PB_clicked();
  void on_upload_PB_clicked();

 private:
  Ui::File* ui_;
  Uploader* uploader_;              // 页面拥有的上传控制器，同一时刻一个活动任务。
  QLabel* upload_status_;           // 摘要、查询、传输、校验、秒传完成和错误信息。
  QProgressBar* upload_progress_;   // 依据服务端确认值显示；摘要/查询/校验时为不确定进度。
  QElapsedTimer upload_clock_;      // 从任务开始计时，用于显示含准备阶段的平均速度。
  QPushButton *pause_upload_,  // 请求在安全边界暂停，最终校验阶段禁用。
              *resume_upload_, // 有待完成记录且控制器闲置时可恢复，调用前检查连接。
              *cancel_upload_; // 经确认后取消未完成任务，不删除已完成用户文件。
  qint64 speed_base_ = 0; // 恢复时的确认偏移，速度仅统计本次新传输字节。
};

#endif  // FILE_H_
