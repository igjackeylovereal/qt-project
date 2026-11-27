#ifndef FASTUPLOAD_H
#define FASTUPLOAD_H

#include <QJsonObject>
#include <QString>
#include <memory>
class QLockFile;

/**
 * @brief 绑定当前连接的任务句柄；身份和确认进度保存在磁盘检查点，可重新Prepare恢复。
 *
 * prepare() 建立会话；未命中时由 chunk() 顺序写入，finish() 校验并发布。
 * 命中已有完整内容时，prepare() 直接建立用户文件硬链接并标记完成。
 *
 * 不包含 socket/QObject。会话由 MyTcpSocket 与异步任务通过 shared_ptr 共享，
 * 以保证连接断开后，正在执行的文件操作仍持有有效对象。
 * 同一会话必须由调用方串行访问；shared_ptr 只管理生命周期，不保证字段线程安全。
 */
struct FastUploadSession {
    QString owner,     ///< 已登录连接对应的用户名；来自认证上下文，不采信请求中的身份。
            root,      ///< 服务端文件根目录的绝对路径；对象缓存保存于同级 .transfer-store。
            target,    ///< 当前用户目录下的目标文件绝对路径，发布后为内容对象的硬链接。
            hash,      ///< 预期内容的 SHA-256，小写十六进制；首次上传完成时重新计算验证。
            id,        ///< 用户、目标、摘要、大小共同派生的稳定任务ID，不作为授权凭据。
            temporary; ///< 可恢复的part路径；当前句柄持锁期间独占，暂停或断线后仍保留。
    qint64 size = 0;     ///< 声明的总字节数，允许为 0；完成前必须与实际内容一致。
    qint64 received = 0; ///< 文件写入并flush、JSON检查点原子提交后才确认的字节数。
    bool completed = false; ///< 目标文件已成功发布或秒传关联已建立，后续不再接收分片。

    QString checkpoint; ///< 本任务JSON；与part同处账号隔离的tasks目录。
    std::shared_ptr<QLockFile> lease; ///< 任务写入锁；最后一个在途工作/连接句柄释放后才解锁。
    bool cancelled = false; ///< 取消后旧句柄不能再追加或完成。
    // 仅释放句柄/锁，保留part和检查点供恢复；只有完成、显式取消、过期清理才删除。
    ~FastUploadSession();
};

/**
 * @brief 服务端秒传与普通上传的文件存储引擎，与网络收发、UI 和数据库解耦。
 *
 * 三阶段：prepare（命中则直接完成）→ chunk（未命中才传数据）→ finish。
 * 完成对象按用户隔离，保存 SHA-256/大小等 JSON 标记；用户目录项用硬链接复用内容。
 * 硬链接要求同卷且文件系统支持，不能用摘要相同替代访问授权。
 *
 * 函数同步执行并可能读取大文件，必须由工作线程调用；JSON 结果由 socket 所属线程发送。
 * 对象发布由实现中的进程内互斥锁保护；不支持多个服务端进程共享存储。
 * ACK顺序：写文件→flush→原子保存检查点→响应。保证已验证的进程重启恢复，
 * 不把flush/QSaveFile等同于整机断电持久化事务。
 */
class FastUpload {
public:
    /**
     * @brief 统一上传入口：优先秒传，否则恢复磁盘任务或创建offset=0的新任务。
     * @param root 服务端配置的文件根目录，不接受客户端指定存储根。
     * @param owner 已认证用户名，决定可访问的用户目录与对象命名空间。
     * @param request version=2/name/directory/sha256/size；directory 为用户根内相对路径，
     *                size 使用十进制字符串；文件名沿用旧列表协议的 31 字节 UTF-8 限制。
     * @param session 输入当前连接会话，成功时输出新会话；已有未完成会话时拒绝另开任务。
     * @return status=complete、instant=true：校验已有对象并建立引用，不需要发送主体；
     *         status=upload：返回稳定任务id、恢复后的offset和chunkSize；
     *         status=error：附带 message，同名不同内容不会被覆盖。
     *
     * 命中须核对完整对象、元数据、大小与真实摘要；part不能当作秒传对象。
     * 未命中时由UploadCheckpoint::open取得写入权并核对恢复偏移，客户端不能指定确认位置。
     */
    static QJsonObject prepare(const QString& root, const QString& owner,
                              const QJsonObject& request,
                              std::shared_ptr<FastUploadSession>& session);

    /**
     * @brief 顺序接收一片数据，检查任务 ID、偏移和剩余大小后写入临时文件。
     * @param offset 正常等于received；已确认范围内的完全重复片核对字节后返回原ACK。
     * @param bytes 非空且最多 256 KiB，不包含协议中的偏移头。
     * @return status=ack 与下一次 offset，或 status=error 与错误信息。
     * ACK表示临时写入和检查点均成功，不表示最终内容已经校验或发布。
     */
    static QJsonObject chunk(const std::shared_ptr<FastUploadSession>& session,
                            const QString& id, qint64 offset, const QByteArray& bytes);

    /**
     * @brief 验证全部字节后发布文件：完整摘要校验 → 对象发布 → 标记提交 → 目标硬链接。
     * @return 全部步骤成功才返回 status=complete；校验失败不会发布用户文件。
     * 支持空文件以及已完成会话的重复完成请求；并发提交时复查并复用已有合法对象。
     * 多个文件操作不是一个数据库事务，具体发布中断窗口见设计文档。
     */
    static QJsonObject finish(const std::shared_ptr<FastUploadSession>& session,
                             const QString& id);

    // 取消本人未完成任务，可在重新认证后凭任务ID操作；root/owner来自服务端认证上下文。
    // 当前句柄持有同一任务锁时复用，否则尝试加锁；其他连接正写入则拒绝。
    // 只删part/检查点，返回cancelled或error；任务已不存在时重复取消仍成功，不删除完成文件。
    static QJsonObject cancel(const QString& root, const QString& owner, const QString& id,
                              const std::shared_ptr<FastUploadSession>& session);

    // Prepare时顺便检查本账号最多1000条JSON，尝试回收超过7天且无活动写入者的任务。
    // 复用cancel的锁与删除规则；不是全盘定时清理，完成对象缓存不在清理范围。
    static void cleanupExpired(const QString& root, const QString& owner);

    /**
     * @brief 根据真实规范路径，检查已存在路径是否位于该用户根目录内。
     * @param directory true 时还要求 path 为目录；false 不额外限定文件或目录类型。
     * 检查登录用户名、用户目录、符号链接及越界路径；不是创建文件的接口。
     * 假定本地存储树由可信服务端管理，不提供对恶意本地目录替换的原子防护。
     */
    static bool allowedPath(const QString& root, const QString& owner,
                            const QString& path, bool directory);
};
#endif
