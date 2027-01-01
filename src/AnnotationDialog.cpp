#include "AnnotationDialog.h"
#include "AnnotationLabelRule.h"
#include "HalconNode.h"
#include "OpencvUtil.h"
#include <QVBoxLayout>
#include <QHBoxLayout>
#include <QPushButton>
#include <QComboBox>
#include <QLabel>
#include <QDir>
#include <QFile>
#include <QTextStream>
#include <QDateTime>
#include <opencv2/imgproc.hpp>
#include <opencv2/imgcodecs.hpp>
#include "ImageFileIO.h"
#include "SessionManager.h"
#include "WindowGeometryPolicy.h"
#include <QGuiApplication>
#include <QScreen>
#include <QShowEvent>

QString AnnotationDialog::writeRefusalReason()
{
    SessionManager *session = SessionManager::instance();
    const QString refusal = session->writeGateRefusal();
    if (!refusal.isEmpty())
        return refusal;
    if (session->isLoggedIn() && !session->canEditScheme())
        return QStringLiteral("当前角色无权修改标注（需要工程师或以上角色）");
    return QString();
}

AnnotationDialog::AnnotationDialog(NodeBase *node, const QString &annotationDir, QWidget *parent)
    : QDialog(parent)
    , m_node(node)
    , m_dir(annotationDir)
{
    setWindowTitle(QStringLiteral("标注 — 框选裁块"));
    resize(960, 680);
    const QString refusal = writeRefusalReason();
    if (refusal.isEmpty())
        QDir().mkpath(m_dir);

    auto *root = new QVBoxLayout(this);
    auto *bar = new QHBoxLayout();
    m_classCombo = new QComboBox();
    m_classCombo->setObjectName(QStringLiteral("annotationClassCombo"));
    m_classCombo->setEditable(true);
    m_classCombo->setMinimumWidth(160);
    auto *drawBtn = new QPushButton(QStringLiteral("在图上画框"));
    drawBtn->setObjectName(QStringLiteral("annotationDrawBoxButton"));
    m_drawBtn = drawBtn;
    auto *refreshBtn = new QPushButton(QStringLiteral("刷新类别"));
    refreshBtn->setObjectName(QStringLiteral("annotationRefreshButton"));
    bar->addWidget(new QLabel(QStringLiteral("类别:")));
    bar->addWidget(m_classCombo);
    bar->addWidget(drawBtn);
    bar->addWidget(refreshBtn);
    bar->addStretch();
    root->addLayout(bar);

    m_hint = new QLabel(QStringLiteral("选择或输入类别名，画框后自动裁块保存到 annotations/类别/。至少 2 类。"));
    m_hint->setObjectName(QStringLiteral("annotationDialogHint"));
    m_hint->setStyleSheet(QStringLiteral("color:#666;"));
    root->addWidget(m_hint);

    m_view = new HalconWindow(this);
    root->addWidget(m_view, 1);

    auto *done = new QPushButton(QStringLiteral("完成"));
    done->setObjectName(QStringLiteral("annotationDoneButton"));
    auto *bottom = new QHBoxLayout();
    bottom->addStretch();
    bottom->addWidget(done);
    root->addLayout(bottom);

    connect(drawBtn, &QPushButton::clicked, this, &AnnotationDialog::onDrawBox);
    connect(refreshBtn, &QPushButton::clicked, this, &AnnotationDialog::refreshClassList);
    connect(done, &QPushButton::clicked, this, &QDialog::accept);
    connect(m_view, &HalconWindow::roiEdited, this, &AnnotationDialog::onRoiEdited);
    // 标注框不支持拖拽改（画完即存裁块），手柄信号不接，避免一次拖拽重复写标注。

    loadImage();
    refreshClassList();
    SessionManager *session = SessionManager::instance();
    connect(session, &SessionManager::sessionChanged, this, [this]() { refreshWriteAccess(); });
    connect(session, &SessionManager::writesLockChanged, this, [this]() { refreshWriteAccess(); });
    refreshWriteAccess();
}

void AnnotationDialog::showEvent(QShowEvent *event)
{
    QDialog::showEvent(event);
    clampToAvailableScreen();
}

void AnnotationDialog::clampToAvailableScreen()
{
    QScreen *scr = screen();
    if (!scr)
        scr = QGuiApplication::primaryScreen();
    if (!scr)
        return;
    const WindowClampResult clamp = clampWindowToAvailable(
        scr->availableGeometry(), frameGeometry(), size());
    if (clamp.sizeChanged)
        resize(clamp.size);
    if (clamp.positionChanged)
        move(clamp.position);
}

void AnnotationDialog::refreshWriteAccess()
{
    const QString refusal = writeRefusalReason();
    const bool writable = refusal.isEmpty();
    if (m_drawBtn)
        m_drawBtn->setEnabled(writable);
    if (m_classCombo)
        m_classCombo->setEnabled(writable);
    if (!writable) {
        if (m_view)
            m_view->setRoiEditable(false);
        if (m_hint)
            m_hint->setText(QStringLiteral("只读模式：%1；标注保存被拒绝").arg(refusal));
    } else if (m_hint && m_hint->text().contains(QStringLiteral("只读模式"))) {
        m_hint->setText(QStringLiteral(
            "选择或输入类别名，画框后自动裁块保存到 annotations/类别/。至少 2 类。"));
    }
}

void AnnotationDialog::loadImage()
{
    auto *hn = qobject_cast<HalconNode *>(m_node);
    if (!hn || !m_view)
        return;
    ImageFrame img(hn->getInputImage());
    if (!img.IsInitialized())
        img = hn->getOutputImage();
    if (img.IsInitialized())
        m_view->setImage(img, QStringLiteral("标注"));
}

bool AnnotationDialog::ensureWriteAllowed(const QString &action)
{
    const QString refusal = writeRefusalReason();
    if (refusal.isEmpty())
        return true;
    if (m_hint)
        m_hint->setText(QStringLiteral("%1被拒绝：%2（未写入标注）").arg(action, refusal));
    return false;
}

void AnnotationDialog::onDrawBox()
{
    if (!ensureWriteAllowed(QStringLiteral("标注")))
        return;
    if (m_view)
        m_view->setRoiEditable(true, RoiType::Rect);
    m_hint->setText(QStringLiteral("在图上拖拽矩形，松手即按当前类别保存裁块。"));
}

void AnnotationDialog::refreshClassList()
{
    const QString cur = m_classCombo->currentText();
    m_classCombo->clear();
    QDir dir(m_dir);
    const QStringList subs = dir.entryList(QDir::Dirs | QDir::NoDotAndDotDot);
    m_classCombo->addItems(subs);
    if (m_classCombo->findText(cur) < 0 && !cur.isEmpty())
        m_classCombo->addItem(cur);
    m_classCombo->setCurrentText(cur.isEmpty() && !subs.isEmpty() ? subs.first() : cur);

    if (!writeRefusalReason().isEmpty())
        return;   // 只读/无权限时浏览类别即可，不得创建或改写 classes.txt
    QFile cls(m_dir + QStringLiteral("/classes.txt"));
    if (cls.open(QIODevice::WriteOnly | QIODevice::Text)) {
        QTextStream ts(&cls);
        for (const QString &s : dir.entryList(QDir::Dirs | QDir::NoDotAndDotDot))
            ts << s << '\n';
        ts.flush();
        // 写失败要有声（2026-10-26 复核 P3）：类别索引落后于实际目录，训练侧会漏类
        if (ts.status() != QTextStream::Ok || !cls.flush())
            m_hint->setText(QStringLiteral("classes.txt 写入失败：%1").arg(cls.errorString()));
    } else {
        m_hint->setText(QStringLiteral("classes.txt 打不开：%1").arg(cls.errorString()));
    }
}

void AnnotationDialog::onRoiEdited(const RoiShape &shape)
{
    if (!ensureWriteAllowed(QStringLiteral("保存标注"))) {
        if (m_view)
            m_view->setRoiEditable(false);
        return;
    }
    auto *hn = qobject_cast<HalconNode *>(m_node);
    if (!hn || !m_view)
        return;
    m_view->setRoiEditable(false);
    const QString cls = m_classCombo->currentText().trimmed();
    if (cls.isEmpty()) {
        m_hint->setText(QStringLiteral("请先填写类别名。"));
        return;
    }
    ImageFrame input(hn->getInputImage());
    if (!input.IsInitialized())
        input = hn->getOutputImage();
    cv::Mat mat = OpencvUtil::imageToMatView(input);
    if (mat.empty())
        return;
    const QRectF r = roiAxisAlignedBounds(shape);
    if (r.width() < 2 || r.height() < 2)
        return;
    const int x = qBound(0, int(r.x()), mat.cols - 1);
    const int y = qBound(0, int(r.y()), mat.rows - 1);
    const int w = qBound(1, int(r.width()), mat.cols - x);
    const int h = qBound(1, int(r.height()), mat.rows - y);
    cv::Mat crop = mat(cv::Rect(x, y, w, h)).clone();

    // 类别名 + 目录落点一次解析（2026-10-26）：白名单 → mkpath → canonical 包含检查都收在
    // annotationClassDir 里，便于用临时目录单测"真的写不出去"（见 UiGuardsTest）。
    QString classDir;
    QString labelWhy;
    if (!annotationClassDir(m_dir, cls, &classDir, &labelWhy)) {
        m_hint->setText(QStringLiteral("类别不可用：%1").arg(labelWhy));
        return;
    }
    const QString path = classDir + QLatin1Char('/')
        + QDateTime::currentDateTime().toString(QStringLiteral("yyyyMMdd_hhmmss_zzz"))
        + QStringLiteral(".png");
    // 检查写盘返回值（2026-10-25 复核 P3-6）：原来返回值直接丢掉，路径含中文、
    // 无写权限、磁盘满时静默失败，界面却照常提示"已保存"——样本凭空丢失，现场以为存上了。
    if (!ImageFileIO::write(path, crop)) {
        m_hint->setText(QStringLiteral("样本保存失败：%1（路径/权限/磁盘？）").arg(path));
        return;
    }
    refreshClassList();
    m_classCombo->setCurrentText(cls);
    m_hint->setText(QStringLiteral("已保存 %1").arg(path));
    m_view->setRoiShape(shape);
    m_view->setRoiHandleEditEnabled(true);
}
