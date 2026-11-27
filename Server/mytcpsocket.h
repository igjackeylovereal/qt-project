#ifndef MYTCPSOCKET_H
#define MYTCPSOCKET_H

#include "msghandler.h"
#include "protocol.h"

#include <QObject>
#include <QTcpSocket>
#include "fastupload.h"

// 自定义 QTcpSocket 子类，负责单个客户端连接的收发与业务路由。
class MyTcpSocket : public QTcpSocket {
  Q_OBJECT
public:
  explicit MyTcpSocket(const QString& storageRoot = QString());
  ~MyTcpSocket();

  QString str_login_name_;   // 当前连接对应的登录用户名。
  MsgHandler* pmh_;          // 业务处理器，HandleMsg 将 PDU 注入后调用其各业务方法。
  QByteArray buffer_;        // 接收缓冲区，用于拼接粘包数据并逐个拆出完整 PDU。
  // 与工作线程共享当前任务句柄；磁盘检查点跨连接保留，句柄/写入锁随暂停或断线释放。
  std::shared_ptr<FastUploadSession> fast_upload_;
  bool upload_busy_ = false; // 同一连接最多一个文件请求正在执行，串行保护会话字段。
  QString storage_root_; // 可注入存储根目录，默认使用服务端配置。
  // 复制请求和认证身份后投递文件工作；完成回调返回本线程，才调用 SendMsg。
  // 不将 PDU 指针或 socket 交给工作线程；QFutureWatcher 随本 socket 管理生命周期。
  // Release仅释放句柄保留进度；Cancel清理任务；结束/失败结果不把写入锁残留在QFuture中。
  void DispatchUpload(Pdu* pdu);

  // 将响应 PDU 写入 socket，并在发送后释放其内存。
  void SendMsg(Pdu* pdu);

  // 根据请求 PDU 的协议类型分发到对应的业务处理函数，返回响应 PDU。
  // 若协议类型无法识别，返回 nullptr 表示不回复。
  Pdu* HandleMsg(Pdu* pdu);

public slots:
  // 由 socket 可读信号触发：读取数据、拼接缓冲区、循环解析完整 PDU 并分发处理。
  void RecvMsg();
  // 断线时释放连接持有的任务句柄、更新在线状态并移除socket，磁盘检查点不删除。
  // 若文件工作尚在途，其shared_ptr仍持有任务和锁；新连接须等原工作结束再Prepare。
  void ClientOffline();
};

#endif // MYTCPSOCKET_H
