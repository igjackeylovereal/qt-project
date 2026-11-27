#ifndef UPLOADER_H_
#define UPLOADER_H_
#include "protocol.h"
#include <QObject>
#include <QTimer>
#include <QDateTime>
#include <QJsonObject>
#include <QLockFile>
#include <memory>

/**
 * @brief 客户端上传控制器：统一处理秒传查询与未命中后的普通上传。
 *
 * 状态流：hash → prepare →（秒传complete，或 read → chunk/ACK循环 → finish → complete）。
 * 暂停/取消是请求边界上的控制分支；恢复不是从旧内存状态直接发送，而是重新走Start/Prepare。
 * 对象留在 UI/socket 所属线程；QtConcurrent 后台计算摘要和读取文件，
 * QFutureWatcher 将结果送回所属线程，再发信号交给 Client 写 socket。
 *
 * 每次只发送一片，收到服务端 ACK 才读取下一片，避免无界堆积发送数据。
 * 待完成任务按账号/端点保存本地JSON；恢复重新计算SHA-256，经Prepare核对服务端偏移。
 * 暂停在请求边界生效，释放服务端写入租约；断线后重新认证再恢复，不保存登录密码。
 */
class Uploader : public QObject {
    Q_OBJECT
public:
    explicit Uploader(QObject* parent = nullptr);

    // 启动一次上传。path 为本地源文件，directory 为服务端用户根内的相对目录。
    // 已有活动任务时不重复启动；先计算 SHA-256，再发 Prepare，不能直接判定秒传。
    void Start(const QString& path, const QString& directory);
    // 登录成功后设置“端点+账号”的本地记录命名空间，切换账号不能复用上一账号的记录。
    // cacheDirectory为空时用Qt应用数据目录；测试可注入临时目录。活动任务中不切换上下文。
    void SetContext(const QString& identity, const QString& cacheDirectory = QString());

    // 只检查本地记录文件是否存在，用于按钮状态；不代表记录有效或服务端任务一定仍存在。
    bool HasPending() const;

    // 从记录找回源路径与目标，再调用Start重新哈希；文件变化则拒绝，offset以Prepare响应为准。
    // 本地测试未启用记录时可使用控制器仍记得的路径；重新认证由外层Client负责。
    void Resume();

    // 只设置暂停意图，等当前哈希、读取或在途请求到达边界后再发Release。
    // 不丢弃服务端part和检查点；正在最终校验发布时不执行中途暂停。
    void Pause();

    // 活动任务先等请求边界再Cancel；闲置任务凭保存的ID取消，不需要重新读取变更后的源文件。
    // File页面负责检查连接；无任务ID时只取消本地记录，服务端遗留记录由过期策略处理。
    // 取消不能撤销已发布用户文件，失败时保留恢复/取消凭据。
    void Cancel();

    // 处理Prepare/Chunk/Finish/Release/Cancel响应；PDU由调用方持有，函数不释放。
    // 核对请求/任务 ID、响应类型及状态，ACK 偏移必须等于上一片的结束位置。
    void HandleResponse(Pdu* pdu);

    // 包含计算摘要、查询、上传和等待校验阶段；界面据此禁用重复上传。
    bool active() const { return active_; }

    // 连接断开时保留本地记录，服务端检查点决定恢复位置。
    void Disconnected();
signals:
    // 将 MakePdu 分配的请求交给唯一接收方 Client::SendMsg，接收方负责 write 后 free。
    // 信号本身不保证网络发送或服务端处理成功，不应连接多个接管指针的接收方。
    void UploadPdu(Pdu* pdu);

    // UI 状态通知；confirmed 为服务端确认字节数，最终完成/秒传完成时为总大小。
    void Status(const QString& text, qint64 confirmed, qint64 total);

    // 服务端确认最终发布成功才触发；instant=true 表示本次未发送文件数据分片。
    void Completed(bool instant);

    // 传递可显示的失败原因，不表示该连接仍可继续使用。
    void ErrorMsg(const QString& message);

    // 超时或源文件读取异常时要求关闭连接，防止继续使用服务端未完成的旧会话。
    void ResetConnection();
private:
    // 读取本账号/端点的待完成描述，不读取权威进度；空对象可能表示不存在或记录异常。
    QJsonObject Pending() const;

    // 原子保存version、源路径、相对目标、摘要、大小和任务ID，不保存密码或权威offset。
    // 首次Prepare前保存一次，收到任务ID后再保存；失败时不盲目继续上传。
    bool SavePending();

    // 取得本地记录的QLockFile，防止同机多个客户端同时覆盖同一账号/端点的恢复描述。
    // 不按锁年龄抢占；暂停、取消、完成或失败时释放，进程退出后支持失效锁恢复。
    bool AcquirePending();

    // 尝试删除已完成或明确取消的本地记录；绝不负责删除服务端内容。
    void ForgetPending();

    // 在hash/read/Prepare响应/ACK边界消费control_；true表示已处理控制意图，不应再发下一片。
    // 有ID时发送Release/Cancel并等响应；无ID时只结束本地阶段，避免控制包与数据包并发。
    bool ControlBoundary();
    // 停止等待计时，清除活动标记，通知界面失败；连接清理由相应调用点决定。
    void Fail(const QString& message);

    // 读取一片并发送；全部字节获得 ACK 后发送 Finish，零字节文件直接 Finish。
    void NextChunk();

    // 封装协议帧及任务 ID，启动 120 秒响应超时，交给 socket 所属线程发送。
    void Send(uint type, const QByteArray& body);
    QString path_,        ///< 本地源文件路径，持久化到当前账号的待完成记录。
            directory_,   ///< 用户根内的相对目标目录，由服务端再次检查权限。
            hash_,        ///< 本地流式计算的 SHA-256，服务端普通上传完成时仍需独立核对。
            task_id_,     ///< 服务端返回的稳定任务ID；秒传无须发送Chunk。
            request_id_,  ///< 本次请求代次，关联 Prepare 响应并过滤旧后台任务结果。
            phase_;       ///< hash / prepare / read / chunk / finish / pause / cancel。
    QString journal_, ///< 本账号/端点的待完成JSON路径；空路径用于不启用日志的测试调用。
            control_; ///< 空字符串、pause或cancel；是等待执行的意图，不是最终任务结果。
    std::unique_ptr<QLockFile> journal_lease_; ///< 本地记录独占锁，与服务端part写入锁是两把不同的锁。
    qint64 size_ = 0,      ///< 开始计算摘要时记录的源文件总字节数。
           confirmed_ = 0,///< 已确认偏移，不等于 socket 已写入或已排队的字节数。
           sent_end_ = 0; ///< 当前唯一待确认分片的结束偏移，用于验证 ACK。
    QDateTime modified_;   ///< 源文件修改时间，用于检测变化；不是文件快照或完整性证明。
    bool active_ = false;  ///< 当前控制器是否正在执行一次上传。
    QTimer timeout_;       ///< 网络响应单次超时；本地哈希阶段不使用此计时器。
};
#endif
