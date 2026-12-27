#pragma once
// OpenCV ML 分类器训练/推理核心（纯 C++，供节点与测试共用）
// 训练：目录 <trainDir>/<类别名>/*.png|jpg|bmp -> ANN_MLP 模型 (.yaml)
// 推理：加载模型 -> 特征 -> 类别 + 置信度
#include <opencv2/core.hpp>
#include <opencv2/imgproc.hpp>
#include <opencv2/imgcodecs.hpp>
#include <opencv2/objdetect.hpp>
#include <opencv2/ml.hpp>
#include <algorithm>
#include <random>
#include <functional>
#include <cstdlib>
#include <fstream>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <string>
#include <vector>

namespace ClsTrainer {

/// 路径与类名来自 std::filesystem / OpenCV 的窄字符串（Windows 上是本地代码页）。
/// 拼进错误文案前转成 UTF-8，避免与 UTF-8 字面量混用后界面显示乱码。
inline std::string messageText(const std::string &local)
{
    try {
        return std::filesystem::path(local).u8string();
    } catch (...) {
        return local;
    }
}

struct TrainStats {
    bool ok = false;
    int samples = 0;
    int classes = 0;
    int featDim = 0;
    std::string error;
    std::string warning;   /// 非致命问题（如元数据未落盘），UI 需显示
};

struct Model {
    bool loaded = false;
    int featureMode = 0;
    int featDim = 0;
    std::vector<std::string> classNames;
    cv::Ptr<cv::ml::ANN_MLP> mlp;
    std::string error;
};

struct PredictResult {
    bool ok = false;
    int classId = -1;
    std::string className;
    float confidence = 0.f;
    std::string error;
};

// 特征提取：mode 0 = HOG 64x64（1764 维，归一化到 [0,1]）
//           mode 1 = 32x32 灰度拉平（1024 维，除以 255）
inline bool extractFeature(const cv::Mat &img, int mode, std::vector<float> &feat)
{
    cv::Mat g;
    if (img.empty()) return false;
    // 只接受 8 位（2026-10-25 复核 P2）：mode 1 的分母写死 /255，16 位图会静默压成一片黑。
    // 只接受 8 位（2026-10-25 复核 P2）：mode 1 的分母写死 /255，16 位图会静默压成一片黑。
    // 本函数无 error 出参，调用方（Trainer）对 false 会给出自己的原因串。
    if (img.depth() != CV_8U)
        return false;
    if (img.channels() == 3)
        cv::cvtColor(img, g, cv::COLOR_BGR2GRAY);
    else if (img.channels() == 1)
        g = img;
    else
        return false;

    if (mode == 1) {
        cv::Mat small, f;
        cv::resize(g, small, cv::Size(32, 32), 0, 0, cv::INTER_AREA);
        small.convertTo(f, CV_32F);
        feat.assign(f.begin<float>(), f.end<float>());
        for (auto &v : feat) v /= 255.0f;
        return !feat.empty();
    }
    // HOG 64x64
    cv::Mat small;
    cv::resize(g, small, cv::Size(64, 64), 0, 0, cv::INTER_AREA);
    cv::HOGDescriptor hog(cv::Size(64, 64), cv::Size(16, 16), cv::Size(8, 8),
                          cv::Size(8, 8), 9);
    hog.compute(small, feat);
    float mx = 0.f;
    for (float v : feat) mx = std::max(mx, std::fabs(v));
    if (mx > 0.f)
        for (auto &v : feat) v /= mx;
    return !feat.empty();
}

// 训练：trainDir/<类别名>/*.img -> savePath(.yaml)
/// 数据增广（2026-10-27 训练向导第二片）：小样本现场最常见的问题是"样本不够"。
/// 这里做**确定性**增广（同 seed 同结果），否则评估的可复现性会被增广随机性破坏。
struct AugmentOptions {
    bool enabled = false;
    int factor = 2;              // 每张原图扩成 N 张（含原图）
    unsigned seed = 42;
    double rotateDeg = 8.0;      // ±度
    double brightness = 20.0;    // ±灰阶
    double noiseSigma = 6.0;     // 高斯噪声标准差
    bool horizontalFlip = true;
};

/// 对单张灰度图生成第 k 个增广变体（k=0 为原图）
inline cv::Mat augmentSample(const cv::Mat &src, int k, const AugmentOptions &aug,
                             unsigned seedBase)
{
    if (k <= 0 || src.empty())
        return src.clone();
    std::mt19937 rng(seedBase + (unsigned)k * 7919u);
    cv::Mat img = src.clone();

    if (aug.horizontalFlip && (rng() % 2u == 0))
        cv::flip(img, img, 1);

    if (aug.rotateDeg > 0.01) {
        std::uniform_real_distribution<double> dist(-aug.rotateDeg, aug.rotateDeg);
        const double ang = dist(rng);
        const cv::Point2f c(img.cols * 0.5f, img.rows * 0.5f);
        const cv::Mat M = cv::getRotationMatrix2D(c, ang, 1.0);
        cv::warpAffine(img, img, M, img.size(), cv::INTER_LINEAR, cv::BORDER_REFLECT);
    }

    if (aug.brightness > 0.01) {
        std::uniform_real_distribution<double> dist(-aug.brightness, aug.brightness);
        img.convertTo(img, -1, 1.0, dist(rng));
    }

    if (aug.noiseSigma > 0.01) {
        // 零均值噪声（2026-10-27 P3-1，两轮修正）：
        //  一版 saturate_cast<N(0,σ)> 把负值钳成 0（实测 53% 像素为 0、提亮 +2.4 灰阶）；
        //  二版"先减 128 再加噪"仍在 8U 域做减法，负值照样钳成 0（实测均值 132）。
        // 正解：整段在 16S 域做，最后一次性饱和回 8U——只要图不贴 0/255，均值就是零偏。
        cv::Mat signedImg;
        img.convertTo(signedImg, CV_16SC1);
        cv::Mat noise(img.size(), CV_16SC1);
        std::normal_distribution<double> nd(0.0, aug.noiseSigma);
        for (int y = 0; y < noise.rows; ++y)
            for (int x = 0; x < noise.cols; ++x)
                noise.at<short>(y, x) = short(std::lround(nd(rng)));
        signedImg += noise;
        signedImg.convertTo(img, img.type());
    }
    return img;
}

/// 确定性验证集划分（2026-10-27 P2-2）：train 与 evaluate **必须用同一函数**——否则
/// "验证准确率"是模型训练时见过的样本（in-sample），过拟合模型会虚高到接近 100%。
/// 返回升序的验证下标。
inline std::vector<size_t> validationSplit(size_t n, double ratio, unsigned seed, size_t classIdx)
{
    std::vector<size_t> order(n);
    for (size_t i = 0; i < n; ++i) order[i] = i;
    std::mt19937 rng(seed + (unsigned)classIdx * 7919u);
    std::shuffle(order.begin(), order.end(), rng);
    const double r = (ratio < 0.05) ? 0.05 : (ratio > 0.95 ? 0.95 : ratio);
    const size_t valCount = std::max<size_t>(1, size_t(double(n) * r));
    std::vector<size_t> val(order.begin(), order.begin() + std::min(valCount, n));
    std::sort(val.begin(), val.end());
    return val;
}

/// 进度/取消回调（2026-10-27）：训练在工作线程跑，UI 需要知道进度并能取消。
/// done/total 以"样本数"为单位（含增广变体）。
using ProgressFn = std::function<void(int done, int total)>;
using CancelFn = std::function<bool()>;

/// 模型元数据（2026-10-28 P2）：训练时的特征模式/验证比例/seed/类别必须随模型落盘。
/// 否则评估若用了不同比例，「留出验证集」就会重新包含训练样本——P2-2 只守住了"不改滑块"的情形。
struct ModelMeta {
    bool found = false;
    int featureMode = 0;
    double validationRatio = 0.3;
    unsigned seed = 42;
    int fileCount = 0;   /// 训练时**候选文件数**（留出与增广之前，逐类 files.size() 求和）——
                         /// 与评估侧同一口径，用于检测数据集是否已变
    std::vector<std::string> classNames;
};

inline std::string modelMetaPath(const std::string &modelPath)
{
    return modelPath + ".meta";
}

inline bool saveModelMeta(const std::string &modelPath, const ModelMeta &m)
{
    std::ofstream f(modelMetaPath(modelPath), std::ios::trunc);
    if (!f)
        return false;
    f << "featureMode " << m.featureMode << "\n"
      << "validationRatio " << m.validationRatio << "\n"
      << "seed " << m.seed << "\n"
      << "fileCount " << m.fileCount << "\n";
    // 类名按行写/读（2026-10-28 复核）：用 >> 读会被空格截断
    for (const auto &c : m.classNames)
        f << "class " << c << "\n";
    f.flush();
    return bool(f);
}

inline ModelMeta loadModelMeta(const std::string &modelPath)
{
    ModelMeta m;
    std::ifstream f(modelMetaPath(modelPath));
    if (!f)
        return m;
    std::string line;
    while (std::getline(f, line)) {
        if (line.rfind("featureMode ", 0) == 0)
            m.featureMode = std::atoi(line.c_str() + 12);
        else if (line.rfind("validationRatio ", 0) == 0)
            m.validationRatio = std::atof(line.c_str() + 16);
        else if (line.rfind("seed ", 0) == 0)
            m.seed = unsigned(std::atoi(line.c_str() + 5));
        else if (line.rfind("fileCount ", 0) == 0)
            m.fileCount = std::atoi(line.c_str() + 10);
        else if (line.rfind("class ", 0) == 0)
            m.classNames.push_back(line.substr(6));   // 整行取，含空格也完整
    }
    m.found = true;
    return m;
}

inline TrainStats trainFromDir(const std::string &dir, const std::string &savePath,
                               int featureMode, int hiddenNeurons, int maxIterations,
                               const AugmentOptions &aug = AugmentOptions(),
                               double validationRatio = 0.0, unsigned seed = 42,
                               const ProgressFn &progress = ProgressFn(),
                               const CancelFn &shouldCancel = CancelFn())
{
    TrainStats st;
    namespace fs = std::filesystem;
    std::error_code ec;
    if (!fs::is_directory(dir, ec)) {
        st.error = "训练目录不存在: " + messageText(dir);
        return st;
    }
    // 收集类别目录（按名字排序，保证标签稳定）
    std::vector<std::string> classDirs;
    for (const auto &e : fs::directory_iterator(dir, ec)) {
        if (!e.is_directory(ec)) continue;
        const std::string name = e.path().filename().string();
        if (!name.empty() && name[0] != '.') classDirs.push_back(name);
    }
    std::sort(classDirs.begin(), classDirs.end());
    if (classDirs.size() < 2) {
        st.error = "类别数不足（至少 2 个子目录）";
        return st;
    }

    std::vector<std::vector<float>> feats;
    std::vector<int> labels;
    const std::vector<std::string> exts = {".png", ".jpg", ".jpeg", ".bmp"};
    int candidateFiles = 0;   // 候选文件总数（P2：与评估侧同口径）
    for (size_t ci = 0; ci < classDirs.size(); ++ci) {
        const fs::path cdir = fs::path(dir) / classDirs[ci];
        // 先收集+排序，再按 validationSplit 留出验证集（2026-10-27 P2-2）：
        // 与 evaluateFromDir 用同一划分，训练不得见验证样本，准确率才是泛化指标。
        std::vector<std::string> files;
        for (const auto &e : fs::directory_iterator(cdir, ec)) {
            if (!e.is_regular_file(ec)) continue;
            std::string lower = e.path().extension().string();
            std::transform(lower.begin(), lower.end(), lower.begin(),
                           [](unsigned char c) { return (char)std::tolower(c); });
            if (std::find(exts.begin(), exts.end(), lower) == exts.end()) continue;
            files.push_back(e.path().string());
        }
        std::sort(files.begin(), files.end());
        candidateFiles += int(files.size());   // 留出/增广之前的候选数（2026-10-28 P2 修正口径）
        std::vector<size_t> valIdx;
        if (validationRatio > 0.001)
            valIdx = validationSplit(files.size(), validationRatio, seed, ci);
        for (size_t fi = 0; fi < files.size(); ++fi) {
            if (std::binary_search(valIdx.begin(), valIdx.end(), fi))
                continue;   // 验证样本：训练不得见
            if (shouldCancel && shouldCancel()) {
                st.error = "训练被用户取消";
                return st;
            }
            cv::Mat img = cv::imread(files[fi], cv::IMREAD_GRAYSCALE);
            if (img.empty()) continue;
            std::vector<float> f;
            if (!extractFeature(img, featureMode, f) || f.empty()) continue;
            feats.push_back(std::move(f));
            labels.push_back((int)ci);
            if (progress)
                progress(int(feats.size()), -1);   // total 在下面补
            // 增广变体（2026-10-27）：确定性，同 seed 同结果
            if (aug.enabled && aug.factor > 1) {
                for (int k = 1; k < aug.factor; ++k) {
                    cv::Mat augImg = augmentSample(img, k, aug,
                                                   aug.seed + (unsigned)feats.size());
                    std::vector<float> fa;
                    if (!extractFeature(augImg, featureMode, fa) || fa.empty())
                        continue;
                    feats.push_back(std::move(fa));
                    labels.push_back((int)ci);
                }
            }
        }
    }
    if ((int)feats.size() < (int)classDirs.size() * 2) {
        st.error = "样本不足（每类至少 2 张有效图）";
        return st;
    }
    const int dim = (int)feats[0].size();
    const int C = (int)classDirs.size();
    const int N = (int)feats.size();

    cv::Mat samples(N, dim, CV_32F);
    for (int i = 0; i < N; ++i)
        for (int j = 0; j < dim; ++j)
            samples.at<float>(i, j) = feats[i][j];
    // one-hot 目标
    cv::Mat responses(N, C, CV_32F, cv::Scalar(0.f));
    for (int i = 0; i < N; ++i) responses.at<float>(i, labels[i]) = 1.f;

    cv::Ptr<cv::ml::ANN_MLP> mlp = cv::ml::ANN_MLP::create();
    const cv::Mat layers = (cv::Mat_<int>(1, 3) << dim, std::max(4, hiddenNeurons), C);
    mlp->setLayerSizes(layers);
    mlp->setActivationFunction(cv::ml::ANN_MLP::SIGMOID_SYM, 1.0, 1.0);
    mlp->setTrainMethod(cv::ml::ANN_MLP::BACKPROP, 0.001, 0.1);
    mlp->setTermCriteria(cv::TermCriteria(cv::TermCriteria::COUNT + cv::TermCriteria::EPS,
                                          std::max(50, maxIterations), 1e-5));
    if (!mlp->train(samples, cv::ml::ROW_SAMPLE, responses)) {
        st.error = "训练失败";
        return st;
    }

    // 保存：先写模型根节点，再以 APPEND 模式追加元数据（同一 yaml 文件）
    try {
        mlp->save(savePath);
    // 记录训练时的划分参数（2026-10-28 P2）：评估必须用同一组，否则留出验证集失效
    {
        ModelMeta mt;
        mt.featureMode = featureMode;
        mt.validationRatio = validationRatio;
        mt.seed = seed;
        mt.fileCount = candidateFiles;   // 候选文件数（不含增广、未扣留出）
        mt.classNames = classDirs;
        if (!saveModelMeta(savePath, mt)) {
            // 静默失败会让评估回退到滑块比例（P2 那个坑原样回来）——必须报出来
            st.warning = "元数据未落盘（磁盘满/无权限？）：评估的验证比例将回退到界面设置";
        }
    }
        cv::FileStorage fs(savePath, cv::FileStorage::APPEND);
        if (!fs.isOpened()) {
            st.error = "无法写入模型文件: " + messageText(savePath);
            return st;
        }
        fs << "featureMode" << featureMode;
        fs << "featDim" << dim;
        fs << "classCount" << C;
        for (int i = 0; i < C; ++i)
            fs << ("className_" + std::to_string(i)) << classDirs[i];
        fs.release();
        {
            const fs::path clsPath = fs::path(savePath).parent_path() / "classes.txt";
            FILE *fp = nullptr;
#ifdef _WIN32
            fopen_s(&fp, clsPath.string().c_str(), "w");
#else
            fp = std::fopen(clsPath.string().c_str(), "w");
#endif
            if (fp) {
                for (const auto &n : classDirs)
                    std::fprintf(fp, "%s\n", n.c_str());
                std::fclose(fp);
            }
        }
    } catch (const cv::Exception &e) {
        st.error = std::string("保存模型异常: ") + e.what();
        return st;
    }

    st.ok = true;
    st.samples = N;
    st.classes = C;
    st.featDim = dim;
    return st;
}

inline Model loadModel(const std::string &path)
{
    Model m;
    cv::FileStorage fs(path, cv::FileStorage::READ);
    if (!fs.isOpened()) {
        m.error = "无法打开模型文件: " + messageText(path);
        return m;
    }
    m.featureMode = (int)fs["featureMode"];
    m.featDim = (int)fs["featDim"];
    const int C = (int)fs["classCount"];
    for (int i = 0; i < C; ++i) {
        std::string name;
        fs["className_" + std::to_string(i)] >> name;
        m.classNames.push_back(name);
    }
    const cv::FileNode fn = fs["opencv_ml_ann_mlp"];
    fs.release();
    if (fn.empty()) {
        m.error = "模型文件缺少 ANN_MLP 数据";
        return m;
    }
    // 按文件名重新打开读模型根（比 FileNode 加载更稳，兼容 APPEND 元数据共存）
    m.mlp = cv::ml::ANN_MLP::load(path);
    if (m.mlp.empty()) {
        m.error = "ANN_MLP 加载失败";
        return m;
    }
    m.loaded = true;
    return m;
}

inline PredictResult predict(const Model &m, const cv::Mat &img)
{
    PredictResult r;
    if (!m.loaded || m.mlp.empty()) {
        r.error = m.error.empty() ? "模型未加载" : m.error;
        return r;
    }
    std::vector<float> f;
    if (!extractFeature(img, m.featureMode, f) || f.empty()) {
        r.error = "特征提取失败";
        return r;
    }
    if ((int)f.size() != m.featDim) {
        r.error = "特征维度与模型不符";
        return r;
    }
    cv::Mat row(1, (int)f.size(), CV_32F);
    for (size_t j = 0; j < f.size(); ++j) row.at<float>(0, (int)j) = f[j];
    cv::Mat out;
    m.mlp->predict(row, out);
    if (out.empty()) {
        r.error = "预测失败";
        return r;
    }
    // softmax 归一化求置信度
    float mx = -1e30f;
    int best = -1;
    for (int i = 0; i < out.cols; ++i) {
        const float v = out.at<float>(0, i);
        if (v > mx) { mx = v; best = i; }
    }
    float sum = 0.f;
    for (int i = 0; i < out.cols; ++i) sum += std::exp(out.at<float>(0, i) - mx);
    r.ok = true;
    r.classId = best;
    r.className = (best >= 0 && best < (int)m.classNames.size()) ? m.classNames[best]
                                                                 : std::string();
    r.confidence = (sum > 0.f) ? (1.f / sum) : 0.f;
    return r;
}

/// 评估结果（2026-10-27 训练向导）：准确率 + 混淆矩阵，用于训练后立即看出模型质量。
struct EvalResult {
    bool ok = false;
    int total = 0;
    int correct = 0;
    double accuracy = 0.0;
    std::vector<std::string> classNames;                 // 行列同序（类目录名字典序）
    std::vector<std::vector<int>> confusion;             // confusion[真][预]
    std::string error;
    double usedValidationRatio = 0.0;   // 实际用的比例（模型 meta 优先）
    bool inSample = false;              // AA1：训练时未留验证集（ratio=0）⇒ 样本内评估，不得当留出指标
    std::string warning;                // 非致命提示（meta 缺失/数据集已变等）
};

/// 在目录上评估已有模型（2026-10-27）：按 seed 确定性划分验证集，训练集不计入准确率。
/// 为什么按 seed 划分而不是随机：评估结果要可复现（同一数据集两次读数必须一致），
/// 否则"训练前后对比"没有基准。
inline EvalResult evaluateFromDir(const std::string &modelPath, const std::string &dir,
                                  int featureMode, double validationRatio = 0.3,
                                  unsigned seed = 42,
                                  const ProgressFn &progress = ProgressFn(),
                                  const CancelFn &shouldCancel = CancelFn())
{
    EvalResult ev;
    namespace fs = std::filesystem;
    std::error_code ec;
    // 训练时记录的划分参数优先（2026-10-28 P2）：滑块事后被改也不会让验证集混入训练样本
    ModelMeta meta;
    {
        meta = loadModelMeta(modelPath);
        if (meta.found) {
            validationRatio = meta.validationRatio;
            seed = meta.seed;
        } else {
            // 旧模型没有 .meta：比例只能用滑块值，可能已与训练时不一致——摘要必须说清
            ev.warning = "该模型没有 .meta（旧版本训练）：验证比例取自界面设置，可能与训练时不一致";
        }
    }
    // AA1：训练节点默认 validationRatio=0（不留出），此前评估侧把它钳到 0.05，
    // 从 100% 参与过训练的样本里抽 5% 冒充"未参与训练"的留出集。明确标记样本内评估。
    const bool noHoldout = (validationRatio <= 0.001);
    ev.inSample = noHoldout;
    if (noHoldout) {
        if (!ev.warning.empty()) ev.warning += "；";
        ev.warning += "该模型训练时未设置留出验证集，本次为样本内评估，不能作为留出准确率";
    }
    Model m = loadModel(modelPath);
    if (!m.loaded) {
        ev.error = m.error.empty() ? ("模型加载失败: " + messageText(modelPath)) : m.error;
        return ev;
    }
    if (!fs::is_directory(dir, ec)) {
        ev.error = "评估目录不存在: " + messageText(dir);
        return ev;
    }

    // 收集样本（类名字典序），每类内部按文件名排序 → 划分可复现
    std::vector<std::string> classDirs;
    for (const auto &e : fs::directory_iterator(dir, ec)) {
        if (!e.is_directory(ec)) continue;
        const std::string name = e.path().filename().string();
        if (!name.empty() && name[0] != '.') classDirs.push_back(name);
    }
    std::sort(classDirs.begin(), classDirs.end());
    if (classDirs.size() < 2) {
        ev.error = "评估需要至少 2 个类别子目录";
        return ev;
    }
    ev.classNames = classDirs;
    const size_t C = classDirs.size();
    // 模型类别集合必须与评估目录一致（2026-10-27 P1/P3-6）：原实现用**目录**类别数 C
    // 去索引**模型** classNames（长度可能更小）——训练 2 类后加第 3 个类目录、直接点评估
    // 就是越界读（release 下 UB）；集合不同还会让混淆矩阵"表头写 C、列里装 B"。
    if (m.classNames.size() != classDirs.size()) {
        ev.error = "模型类别数(" + std::to_string(m.classNames.size())
                   + ")与评估目录类别数(" + std::to_string(C) + ")不一致：请重新训练或改用同一数据集";
        return ev;
    }
    for (size_t i = 0; i < C; ++i) {
        if (m.classNames[i] != classDirs[i]) {
            ev.error = "模型类别与评估目录不一致（第 " + std::to_string(i + 1)
                       + " 个）：模型=" + messageText(m.classNames[i])
                       + " 目录=" + messageText(classDirs[i]);
            return ev;
        }
    }
    ev.confusion.assign(C, std::vector<int>(C, 0));

    const std::vector<std::string> exts = {".png", ".jpg", ".jpeg", ".bmp"};

    int candidateFiles = 0;   // 与训练侧同口径：逐类候选文件数之和（2026-10-28 P2）
    for (size_t ci = 0; ci < C; ++ci) {
        std::vector<std::string> files;
        const fs::path cdir = fs::path(dir) / classDirs[ci];
        for (const auto &e : fs::directory_iterator(cdir, ec)) {
            if (!e.is_regular_file(ec)) continue;
            std::string lower = e.path().extension().string();
            std::transform(lower.begin(), lower.end(), lower.begin(),
                           [](unsigned char c) { return (char)std::tolower(c); });
            if (std::find(exts.begin(), exts.end(), lower) == exts.end()) continue;
            files.push_back(e.path().string());
        }
        std::sort(files.begin(), files.end());
        candidateFiles += int(files.size());

        // AA1：必须与训练侧用同一个划分函数。旧代码评估侧用 seed+ci、训练侧用 seed+ci*7919，
        // ci>=1 时抽中的文件不同，"留出验证集"里混入了训练样本，准确率虚高。
        std::vector<size_t> valIdx;
        if (noHoldout) {
            valIdx.resize(files.size());
            for (size_t i = 0; i < files.size(); ++i) valIdx[i] = i;
        } else {
            valIdx = validationSplit(files.size(), validationRatio, seed, ci);
        }
        for (size_t idx : valIdx) {
            const std::string &f = files[idx];
            if (shouldCancel && shouldCancel()) {
                ev.error = "评估被用户取消";
                return ev;
            }
            if (progress)
                progress(ev.total + 1, -1);
            cv::Mat img = cv::imread(f, cv::IMREAD_GRAYSCALE);
            if (img.empty()) continue;
            PredictResult pr = predict(m, img);
            if (!pr.ok) continue;
            ++ev.total;
            size_t pi = 0;
            bool found = false;
            for (size_t j = 0; j < m.classNames.size(); ++j)
                if (m.classNames[j] == pr.className) { pi = j; found = true; break; }
            if (!found)
                continue;
            ev.confusion[ci][pi] += 1;
            if (pr.className == classDirs[ci]) ++ev.correct;
        }
    }
    if (ev.total == 0) {
        ev.error = "验证集为空（每类样本不足）";
        return ev;
    }
    // 数据集变化检测（2026-10-28 P2 修正）：两边都数**候选文件数**（留出/增广之前）。
    // 原实现训练侧存 feats.size()（扣过留出、含增广）、评估侧反推 total/ratio——两个口径不同，
    // 未改动的数据集也会报"规模不同"（20 张/0.3：训练记 14，评估推 20）。
    if (meta.found && meta.fileCount > 0 && candidateFiles != meta.fileCount) {
        if (!ev.warning.empty()) ev.warning += "；";
        ev.warning += "数据集规模与训练时不同（训练 " + std::to_string(meta.fileCount)
                      + " 个文件，本次 " + std::to_string(candidateFiles)
                      + "）：留出集按当前数据集重新划分";
    }
    ev.accuracy = double(ev.correct) / double(ev.total);
    ev.usedValidationRatio = validationRatio;
    ev.ok = true;
    return ev;
}


}  // namespace ClsTrainer
