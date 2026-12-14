#include "mytcpserver.h"
#include "mytcpsocket.h"
#include "operatedb.h"
#include "protocol.h"
#include "server.h"
#include <QtConcurrent>
#include <QFutureWatcher>
#include <QJsonDocument>
#include <QDataStream>
#include <QDir>

MyTcpSocket::MyTcpSocket(const QString& storageRoot) : storage_root_(storageRoot) {
  setReadBufferSize(2 * 1024 * 1024);
  pmh_ = new MsgHandler;
}

MyTcpSocket::~MyTcpSocket() {
  delete pmh_;
}

// 实现：先做空指针保护，再将整个 PDU 以字节流写入 socket，最后释放堆内存。
void MyTcpSocket::SendMsg(Pdu* pdu) {
  if (pdu == nullptr) {                    // 空指针保护：处理 HandleMsg 未匹配到协议类型的情况。
    return;
  }
  this->write((char*)pdu, pdu->total_len); // 按 PDU 协议头记录的 total_len 字段写入完整字节流。
  free(pdu);                               // 业务处理函数通过 MakePdu 在堆上分配，此处负责释放。
  pdu = nullptr;                           // 防御性置空，防止函数后续扩展时意外复用已释放指针。
}

// 已废弃：原先每次读固定长度，无法处理粘包，现改用 RecvMsg() 的缓冲区方案。
// Pdu* MyTcpSocket::ReadMsg() {
//   qDebug() << "ReadMsg 接收消息长度" << this->bytesAvailable();
//   uint pdu_len = 0;
//   this->read((char*)&pdu_len, sizeof(uint));
//   uint msg_len = pdu_len - sizeof(Pdu);
//   Pdu* pdu = MakePdu(msg_len);
//   this->read((char*)pdu + sizeof(uint), pdu_len - sizeof(uint));
//   return pdu;
// }

// 实现：先将 pdu 注入业务处理器，再按类型走 switch-case 路由到具体方法。
Pdu* MyTcpSocket::HandleMsg(Pdu* pdu) {
//         << "pdu->msg" << pdu->msg;
  Pdu* respdu = nullptr;                     // 初始为空：unknown 类型不回复。
  pmh_->pdu_ = pdu;                          // 注入请求 PDU，各业务方法从中读取 data/msg 字段。

  if (pdu->type == kMkdirRequest || pdu->type == kFlushFileRequest ||
      pdu->type == kDelFileRequest || pdu->type == kRenameFileRequest) {
    QString path = QString::fromUtf8(QByteArray(pdu->msg, pdu->msg_len).split('\0').first());
    QString root = QDir(Server::GetInstance().str_root_path_).absolutePath();
    if (!FastUpload::allowedPath(root, str_login_name_, path, pdu->type != kDelFileRequest)) {
      disconnectFromHost(); return nullptr;
    }
    if (pdu->type == kMkdirRequest || pdu->type == kRenameFileRequest) {
      auto safeName = [](const QByteArray& bytes) {
        QString name = QString::fromUtf8(bytes.split('\0').first());
        return !name.isEmpty() && name != "." && name != ".." &&
          !name.contains('/') && !name.contains('\\') && !name.contains(':');
      };
      if (!safeName(QByteArray(pdu->data, 32)) ||
          (pdu->type == kRenameFileRequest && !safeName(QByteArray(pdu->data + 32, 32)))) {
        disconnectFromHost(); return nullptr;
      }
    }
  }
  switch (pdu->type) {
  case kCallSignal:
    MyTcpServer::GetInstance().calls_.Handle(str_login_name_, QByteArray(pdu->msg, int(pdu->msg_len)));
    return nullptr;
  case kFastUploadPrepare:
  case kFastUploadChunk:
  case kFastUploadFinish:
  case kFastUploadRelease:
  case kFastUploadCancel:
    DispatchUpload(pdu);
    return nullptr;
  // ===== 注册 & 登录 =====
  case kRegistRequest: {
    respdu = pmh_->Regist();
    break;
  }
  case kLoginRequest: {
    respdu = pmh_->Login(str_login_name_);
    break;
  }
  // ===== 查找 & 在线用户 =====
  case kFindUserRequest: {
    respdu = pmh_->FindUser();
    break;
  }
  case kOnlineUserRequest: {
    respdu = pmh_->OnlineUser();
    qDebug() << "str_login_name_" << str_login_name_;
    break;
  }
  // ===== 好友管理 =====
  case kAddFriendRequest: {
    respdu = pmh_->AddFriend();
    break;
  }
  case kAddFriendAgreeRequest: {
    respdu = pmh_->AddFriendAgree();
    break;
  }
  case kFlushFriendRequest: {
    respdu = pmh_->FlushFriend();
    break;
  }
  case kDelFriendRequest: {
    respdu = pmh_->DelFriend();
    break;
  }
  // ===== 聊天 =====
  case kChatRequest: {
    respdu = pmh_->Chat();
    break;
  }
  // ===== 文件操作 =====
  case kMkdirRequest: {
    respdu = pmh_->Mkdir();
    break;
  }
  case kFlushFileRequest: {
    respdu = pmh_->FlushFile();
    break;
  }
  case kDelFileRequest: {
    respdu = pmh_->DelFile();
    break;
  }
  case kRenameFileRequest: {
    respdu = pmh_->RenameFile();
    break;
  }
  // ===== 文件上传 =====
  case kUploadFileInitRequest: {
    // 旧上传协议没有摘要、权限和完整性保证，升级后拒绝旧写入。
    respdu = MakePdu();
    respdu->type = kUploadFileInitRespond;
    break;
  }
  case kUploadFileDataRequest: {
    disconnectFromHost();
    break;
  }
  default:                                   // 无法识别的协议类型，不回复。
    break;
  }

  return respdu;
}

void MyTcpSocket::DispatchUpload(Pdu* pdu) {
  const uint responseType = pdu->type + 1;
  const QString responseId = QString::fromLatin1(pdu->data, 36);
  const QString responseRequestId = QJsonDocument::fromJson(QByteArray(pdu->msg, pdu->msg_len)).object()["requestId"].toString();
  auto respond = [this, responseType, responseId, responseRequestId](const QJsonObject& object) {
    QJsonObject result = object;
    result["requestId"] = responseRequestId;
    if (responseType != kFastUploadPrepareReply) result["id"] = responseId;
    const QByteArray body = QJsonDocument(result).toJson(QJsonDocument::Compact);
    Pdu* response = MakePdu(body.size());
    response->type = responseType;
    memcpy(response->msg, body.constData(), body.size());
    SendMsg(response);
  };
  if (str_login_name_.isEmpty() || upload_busy_ ||
      (pdu->type != kFastUploadPrepare && fast_upload_ && fast_upload_->owner != str_login_name_)) {
    respond({{"status", "error"}, {"message", QStringLiteral("未登录或前一个上传请求尚未完成")}});
    return;
  }
  const uint type = pdu->type;
  const QByteArray body(pdu->msg, pdu->msg_len);
  const QString id = QString::fromLatin1(pdu->data, 36);
  const QString owner = str_login_name_;
  const QString root = storage_root_.isEmpty() ? QDir(Server::GetInstance().str_root_path_).absolutePath() : storage_root_;
  auto session = fast_upload_;
  upload_busy_ = true;
  struct Result { QJsonObject response; std::shared_ptr<FastUploadSession> session; };
  auto* watcher = new QFutureWatcher<Result>(this);
  connect(watcher, &QFutureWatcher<Result>::finished, this, [this, watcher, respond]() {
    Result result = watcher->result();
    fast_upload_ = result.session;
    upload_busy_ = false;
    const QString status = result.response["status"].toString();
    if (status == "error" || status == "paused" || status == "cancelled" || status == "complete")
      fast_upload_.reset(); // 释放写入租约；结果仍持有句柄至本回调结束。
    if (state() == QAbstractSocket::ConnectedState) respond(result.response);
    watcher->deleteLater();
  });
  watcher->setFuture(QtConcurrent::run([type, body, id, owner, root, session]() mutable {
    QJsonObject response;
    if (type == kFastUploadPrepare) {
      response = FastUpload::prepare(root, owner, QJsonDocument::fromJson(body).object(), session);
    } else if (type == kFastUploadChunk) {
      QDataStream stream(body);
      stream.setByteOrder(QDataStream::BigEndian);
      qint64 offset = -1;
      stream >> offset;
      response = FastUpload::chunk(session, id, offset, body.mid(8));
    } else if (type == kFastUploadFinish) {
      response = FastUpload::finish(session, id);
    } else if (type == kFastUploadRelease) {
      response = session && session->id != id
          ? QJsonObject{{"status", "error"}, {"message", QStringLiteral("暂停任务ID不匹配")}}
          : QJsonObject{{"status", "paused"}, {"id", id}};
    } else {
      response = FastUpload::cancel(root, owner, id, session);
    }
    const QString status = response["status"].toString();
    if (status == "error" || status == "paused" || status == "cancelled" || status == "complete")
      session.reset(); // 不把已释放任务的锁留在QFuture结果中，先解锁再响应。
    return Result{response, session};
  }));
}

// 实现：通过 QByteArray 缓冲区拼接数据，循环读取 PDU 头部先判断完整性，再拆包分发。
void MyTcpSocket::RecvMsg() {
  qDebug() << "RecvMsg 接收消息长度" << this->bytesAvailable();

  QByteArray data = this->readAll();             // 从 socket 一次性读出当前所有到达的字节。
  buffer_.append(data);                          // 追加到成员缓冲区，应对粘包场景。
  while (buffer_.size() >= int(sizeof(Pdu))) {
    uint total = 0, payload = 0;
    memcpy(&total, buffer_.constData(), sizeof(uint));
    memcpy(&payload, buffer_.constData() + sizeof(uint), sizeof(uint));
    if (total < sizeof(Pdu) || total > 1024 * 1024 || payload != total - sizeof(Pdu)) {
      buffer_.clear(); abort(); return;
    }
    if (buffer_.size() < int(total)) break;
    QByteArray frame = buffer_.left(total);
    buffer_.remove(0, total);
    Pdu* pdu = reinterpret_cast<Pdu*>(frame.data());
    Pdu* response = HandleMsg(pdu);
    SendMsg(response);
  }
}

void MyTcpSocket::ClientOffline() {
  fast_upload_.reset(); // 保留磁盘进度，释放当前连接对任务的持有；正在执行的工作自行结束。
  OperateDB::GetInstance().handleOffline(str_login_name_.toStdString().c_str());
  MyTcpServer::GetInstance().RemoveSocket(this);
}
