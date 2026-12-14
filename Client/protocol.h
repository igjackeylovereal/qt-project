#ifndef CLIENT_PROTOCOL_H_
#define CLIENT_PROTOCOL_H_

using uint = unsigned int;

enum MessageType {
  kMin = 0,
  kRegistRequest,
  kRegistRespond,
  kLoginRequest,
  kLoginRespond,
  kFindUserRequest,
  kFindUserRespond,
  kOnlineUserRequest,
  kOnlineUserRespond,
  kAddFriendRequest,
  kAddFriendRespond,
  kAddFriendResend,
  kAddFriendAgreeRequest,
  kAddFriendAgreeRespond,
  kFlushFriendRequest,
  kFlushFriendRespond,
  kDelFriendRequest,
  kDelFriendRespond,
  kChatRequest,
  kChatResend,
  kMkdirRequest,
  kMkdirRespond,
  kFlushFileRequest,
  kFlushFileRespond,
  kDelFileRequest,
  kDelFileRespond,
  kRenameFileRequest,
  kRenameFileRespond,
  kUploadFileInitRequest,
  kUploadFileInitRespond,
  kUploadFileDataRequest,
  kUploadFileDataRespond,

  // 秒传与普通上传共用三阶段协议；请求/响应成对连续，服务端通过 type+1 返回响应类型。
  // 准备：msg 为 UTF-8 JSON，携带版本、请求ID、文件名、相对目录、SHA-256、总大小。
  // Prepare version=2；命中对象返回complete/instant=true，否则返回稳定任务ID和确认偏移。
  kFastUploadPrepare = 100,
  kFastUploadPrepareReply,
  // 分片：data 前36字节为任务ID；msg 为8字节大端 qint64 偏移加最多256KiB数据。
  // 响应为JSON ACK与下一偏移；文件flush和原子检查点均成功才确认，不承诺断电事务。
  kFastUploadChunk,
  kFastUploadChunkReply,
  // 完成：data 中携带任务ID；服务端校验完整内容并发布后才返回 complete。
  // 零字节文件同样必须显式完成；错误响应携带 status=error 与 message。
  kFastUploadFinish,
  kFastUploadFinishReply,
  // 连接内请求串行；Release释放写入租约但保留检查点，Cancel只清理本账号任务。
  kFastUploadRelease,
  kFastUploadReleaseReply,
  kFastUploadCancel,
  kFastUploadCancelReply,
  // Version 1 JSON call signaling; old message values remain unchanged.
  kCallSignal = 200,
  kMax = 99999,
};

struct Pdu {
  uint total_len;
  uint msg_len;
  uint type;
  char data[64];
  char msg[];
};

struct FileInfo {
  char name[32];
  int file_type;
};

Pdu* MakePdu(uint msg_len = 0);

#endif  // CLIENT_PROTOCOL_H_
