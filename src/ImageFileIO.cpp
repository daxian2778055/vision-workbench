#include "ImageFileIO.h"

#include <QFile>
#include <QFileInfo>
#include <QSaveFile>

#include <exception>
#include <vector>

namespace {

void setWhy(QString *why, const QString &text)
{
    if (why)
        *why = text;
}

bool writeAll(QIODevice &device, const std::vector<uchar> &bytes)
{
    const qint64 size = static_cast<qint64>(bytes.size());
    return device.write(reinterpret_cast<const char *>(bytes.data()), size) == size;
}

} // namespace

bool ImageFileIO::write(const QString &path, const cv::Mat &image, QString *why,
                        const std::vector<int> &encodeParams)
{
    setWhy(why, QString());
    if (path.trimmed().isEmpty()) {
        setWhy(why, QStringLiteral("路径为空"));
        return false;
    }
    if (image.empty()) {
        setWhy(why, QStringLiteral("图像为空"));
        return false;
    }
    const QString suffix = QFileInfo(path).suffix().toLower();
    if (suffix.isEmpty()) {
        setWhy(why, QStringLiteral("文件名缺少图片扩展名"));
        return false;
    }

    std::vector<uchar> bytes;
    try {
        if (!cv::imencode("." + suffix.toStdString(), image, bytes, encodeParams) || bytes.empty()) {
            setWhy(why, QStringLiteral("图像无法编码为 %1").arg(suffix));
            return false;
        }
    } catch (const std::exception &) {
        setWhy(why, QStringLiteral("图像无法编码为 %1").arg(suffix));
        return false;
    }

    // 新文件没有旧内容要保护，直接写可省掉 QSaveFile 提交时的强制刷盘（存图在节拍内执行）。
    if (!QFileInfo::exists(path)) {
        QFile file(path);
        if (file.open(QIODevice::WriteOnly | QIODevice::NewOnly)) {
            const bool ok = writeAll(file, bytes) && file.flush();
            const QString reason = file.errorString();
            file.close();
            if (ok)
                return true;
            file.remove();
            setWhy(why, reason);
            return false;
        }
        // 判断之后被别的流程抢先建出同名文件：按"已存在"走原子替换
        if (!QFileInfo::exists(path)) {
            setWhy(why, file.errorString());
            return false;
        }
    }

    QSaveFile file(path);
    if (!file.open(QIODevice::WriteOnly) || !writeAll(file, bytes) || !file.commit()) {
        setWhy(why, file.errorString());
        return false;
    }
    return true;
}

cv::Mat ImageFileIO::read(const QString &path, int flags, QString *why)
{
    setWhy(why, QString());
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly)) {
        setWhy(why, file.errorString());
        return {};
    }
    const QByteArray bytes = file.readAll();
    if (bytes.isEmpty()) {
        setWhy(why, QStringLiteral("文件为空"));
        return {};
    }
    try {
        const cv::Mat encoded(1, static_cast<int>(bytes.size()), CV_8UC1,
                              const_cast<char *>(bytes.constData()));
        cv::Mat decoded = cv::imdecode(encoded, flags);
        if (decoded.empty())
            setWhy(why, QStringLiteral("不是可识别的图片格式"));
        return decoded;
    } catch (const std::exception &) {
        setWhy(why, QStringLiteral("图片解码失败"));
        return {};
    }
}

QString ImageFileIO::nameSequenceExhaustedReason()
{
    return QStringLiteral("%n 序号已用尽（1~99999 均被占用）");
}
