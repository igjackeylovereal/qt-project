#ifndef UPLOADCHECKPOINT_H
#define UPLOADCHECKPOINT_H
#include "fastupload.h"
#include <QJsonObject>

/**
 * @brief 服务端续传检查点：将上传进度从连接内存保存到磁盘，供新连接或新进程恢复。
 *
 * 每个任务对应 <taskId>.json、<taskId>.part、<taskId>.lock：
 * JSON保存身份与确认偏移，part保存已接收字节，lock保证只有一个活动写入者。
 * 完整对象的SHA-256校验和秒传发布仍由FastUpload负责，本模块不使用账号数据库。
 *
 * 调用约定：文件工作线程执行，同一任务串行访问；操作前由FastUpload检查账号权限。
 * ACK顺序必须由调用方保证：写part → flush → save检查点成功 → 返回ACK。
 * 单独调用save()不会替调用方刷文件，也不意味着文件和JSON具备跨文件事务或断电保证。
 */
namespace UploadCheckpoint {
// 返回本账号的任务目录：<root>.transfer-store/<SHA256(owner)>/tasks。
// 此函数只计算路径，不创建目录，也不进行身份认证；root通常由调用方转成绝对路径。
QString directory(const QString& root, const QString& owner);

// 将owner、规范target、完整hash和size序列化后计算SHA-256，取前128位转为UUID字符串。
// 相同文件描述可找回同一任务；ID不是授权令牌，恢复仍要比对检查点中的完整身份字段。
QString taskId(const FastUploadSession& task);

// 读取最多64KiB的JSON对象。文件不存在、不可读或格式异常时返回空对象。
// 不在这里校验业务字段；open()根据文件是否已存在及字段内容决定恢复或报错。
QJsonObject read(const QString& path);

// 用QSaveFile原子保存当前身份、size、received(offset)与更新时间。
// 成功返回true；失败不能向客户端确认新进度，调用方应回退内存received。
// 要先完成对应part的写入与flush；确认偏移使用十进制字符串，避免JSON浮点精度问题。
bool save(const FastUploadSession& task);

/**
 * @brief 取得独占写入锁，恢复已有任务或创建offset=0的新任务。
 * @param task 输入owner/root/target/hash/size；成功后补齐id、checkpoint、temporary、lease、received。
 * @return 空字符串表示成功；非空字符串为可显示的失败原因。
 *
 * 锁不按年龄抢占，避免慢上传被另一连接接管；已终止进程的失效锁由Qt检测处理。
 * 恢复必须核对version、身份、目标、摘要、大小和偏移范围：
 * - part长于确认offset：截断没有被检查点确认的尾部。
 * - part短于确认offset或检查点损坏：拒绝恢复，不能静默声称数据完整。
 * - JSON不存在：从0创建检查点；遗留part不代表曾向客户端确认过进度。
 * 失败时task可能已取得锁，调用方应释放失败句柄，不能继续写入。
 */
QString open(FastUploadSession& task);

// 尝试删除task记录的JSON和part，二者不存在也视为成功，任一删除失败返回false。
// 本函数不自行加锁，调用方应保证独占访问；不删除完整对象、用户文件或其他任务。
// 普通断线/暂停不能调用它，否则将丢失续传基础；仅供完成、明确取消或过期清理使用。
bool remove(FastUploadSession& task);
}
#endif
