#pragma once

// ADR-20261223：后端无关图像帧。
// 直接持有 cv::Mat（引用计数共享像素），不包含任何 HALCON 类型或调用。
// 兼容旧 HImage 的最小方法名（IsInitialized/Clear/Width/Height/CountChannels），
// 仅用于降低迁移期改动面，新代码请使用 isInitialized()/clear()/mat()。
#ifndef NOMINMAX
#define NOMINMAX
#endif

#include <opencv2/core.hpp>
#include <QMetaType>
#include <utility>

class ImageFrame
{
public:
    ImageFrame() = default;
    /// 浅拷贝：cv::Mat 引用计数共享像素，不复制数据。
    ImageFrame(const cv::Mat &mat) : m_mat(mat) {}
    ImageFrame(cv::Mat &&mat) : m_mat(std::move(mat)) {}

    ImageFrame(const ImageFrame &) = default;
    ImageFrame(ImageFrame &&) noexcept = default;
    ImageFrame &operator=(const ImageFrame &) = default;
    ImageFrame &operator=(ImageFrame &&) noexcept = default;

    /// 赋值自 cv::Mat（同样为引用计数浅引用）。
    ImageFrame &operator=(const cv::Mat &mat)
    {
        m_mat = mat;
        return *this;
    }
    ImageFrame &operator=(cv::Mat &&mat)
    {
        m_mat = std::move(mat);
        return *this;
    }

    bool isInitialized() const { return !m_mat.empty() && m_mat.data != nullptr; }
    /// 兼容旧 HImage 方法名。
    bool IsInitialized() const { return isInitialized(); }
    bool empty() const { return !isInitialized(); }

    void clear() { m_mat.release(); }
    /// 兼容旧 HImage 方法名。
    void Clear() { clear(); }

    int width() const { return m_mat.cols; }
    int height() const { return m_mat.rows; }
    int channels() const { return m_mat.channels(); }
    int Width() const { return m_mat.cols; }
    int Height() const { return m_mat.rows; }
    int CountChannels() const { return m_mat.channels(); }
    int depth() const { return m_mat.depth(); }
    int type() const { return m_mat.type(); }

    bool isContinuous() const { return m_mat.isContinuous(); }

    /// 只读访问内部矩阵；调用方不得借此修改已发布帧。
    const cv::Mat &mat() const { return m_mat; }
    /// 可写访问（节点私有工作副本/构造输出时使用）。
    cv::Mat &matRef() { return m_mat; }
    /// 深拷贝像素，得到独立矩阵。
    cv::Mat cloneMat() const { return m_mat.clone(); }

private:
    cv::Mat m_mat;
};

Q_DECLARE_METATYPE(ImageFrame)

// 任意包含本头的翻译单元启动时自动注册元类型（C++17 inline 变量单实例），
// 保证跨线程队列信号/字符串 invokeMethod 在测试与主程序里无需各自重复注册。
namespace detail {
struct ImageFrameMetaTypeRegistrar {
    ImageFrameMetaTypeRegistrar()
    {
        static const int registered = qRegisterMetaType<ImageFrame>("ImageFrame");
        Q_UNUSED(registered);
    }
};
inline const ImageFrameMetaTypeRegistrar imageFrameMetaTypeRegistrar{};
} // namespace detail
