#include "FormatNode.h"
#include "DataObject.h"
#include "Port.h"
#include "PortDataType.h"
#include <QVBoxLayout>
#include <QLabel>
#include <QPushButton>
#include <QSignalBlocker>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonArray>
#include <QRegularExpression>

FormatNode::FormatNode(QObject *parent)
    : HalconNode(parent)
{
    setName(QStringLiteral("\u683C\u5F0F\u5316"));
    m_type = OUTPUT;
}

void FormatNode::init()
{
    addInputPort(QStringLiteral("\u8F93\u5165\u6570\u636E"), PortDataType::String);
    addOutputPort(QStringLiteral("\u683C\u5F0F\u5316\u7ED3\u679C"), PortDataType::String);

    m_params[QStringLiteral("template")] = QStringLiteral("OK\r\n");
    m_params[QStringLiteral("outputSuffix")] = QString();
    ParamSpec templateSpec;
    templateSpec.name = QStringLiteral("template");
    templateSpec.type = ParamType::MultiLine;
    templateSpec.defaultValue = QStringLiteral("OK\r\n");
    templateSpec.label = QStringLiteral("格式模板");
    registerParams({
        templateSpec,
        makeStringParam(QStringLiteral("outputSuffix"), QString(), QStringLiteral("输出后缀"))});
    setParamTooltip(QStringLiteral("template"),
                    QStringLiteral("格式模板，可含 {模块号.字段} 与 {global.变量名} 占位符"));
    setParamTooltip(QStringLiteral("outputSuffix"),
                    QStringLiteral("追加在格式化结果末尾的后缀文本（可为空）"));
}

bool FormatNode::process()
{
    // W-2：空载不得绿灯——结果必须由「输入数据」端口算出，统一走基类数据端口契约
    return processDataOutputs();
}

void FormatNode::run(bool /*autoSwitch*/)
{
    // 直接 run() 不经过 process() 的每轮清场：先清上一轮输出；
    // 空模板+空输入轮只 return，不清就会把上一轮格式化结果留给下游。
    clearAllOutputData();
    // 参数唯一来源：本轮取一次（局部快照）——避免逐次加锁，并保证同一轮内模板/后缀一致
    const QString tmpl = getParam(QStringLiteral("template")).toString();
    const QString outputSuffix = getParam(QStringLiteral("outputSuffix")).toString();

    // 获取输入数据
    QString inputStr;
    auto inputData = getInputData(0);
    if (inputData) {
        inputStr = inputData->primaryValue().toString();   // B1：测量结果也参与格式化
    }

    if (tmpl.isEmpty()) {
        // 无模板时直接透传
        if (!inputStr.isEmpty()) {
            auto obj = QSharedPointer<DataObject>::create();
            obj->setData(QVariant(inputStr));
            setOutputData(0, obj);
        }
        return;
    }

    QString output = tmpl;

    // 如果输入是 JSON，尝试替换 {fieldName} 占位符
    if (!inputStr.isEmpty()) {
        QJsonDocument doc = QJsonDocument::fromJson(inputStr.toUtf8());
        if (doc.isObject()) {
            QJsonObject jsonObj = doc.object();
            // 替换 {name} 为对应的 JSON 字段值
            QRegularExpression re(QStringLiteral("\\{([^}]+)\\}"));
            QRegularExpressionMatchIterator it = re.globalMatch(output);
            // 先收集全部替换（位置取自**原始** output），最后从后往前统一应用。
            // 历史缺陷：边迭代边 replace 同一个字符串（注释还写着"从后往前"）——
            // 前一个替换一旦改变长度，后面 match 的偏移全部错位 → 报文错位。
            QList<QPair<int, int>> spans;   // capturedStart, capturedLength
            QList<QString> repls;
            while (it.hasNext()) {
                QRegularExpressionMatch match = it.next();
                QString fieldName = match.captured(1).trimmed();
                QString replacement;
                if (jsonObj.contains(fieldName)) {
                    QJsonValue val = jsonObj[fieldName];
                    if (val.isDouble()) {
                        double d = val.toDouble();
                        if (d == static_cast<int>(d))
                            replacement = QString::number(static_cast<int>(d));
                        else
                            replacement = QString::number(d, 'f', 6);
                    } else if (val.isString()) {
                        replacement = val.toString();
                    } else {
                        replacement = QString::fromUtf8(QJsonDocument(QJsonObject{{fieldName, val}}).toJson(QJsonDocument::Compact));
                    }
                    // Remove trailing zeros for floats
                    if (replacement.contains('.')) {
                        while (replacement.endsWith('0')) replacement.chop(1);
                        if (replacement.endsWith('.')) replacement.chop(1);
                    }
                } else {
                    replacement = QString();
                }
                spans.append({match.capturedStart(), match.capturedLength()});
                repls.append(replacement);
            }
            for (int i = spans.size() - 1; i >= 0; --i)
                output.replace(spans[i].first, spans[i].second, repls[i]);
        }
    }

    output += outputSuffix;

    auto obj = QSharedPointer<DataObject>::create();
    obj->setData(QVariant(output));
    setOutputData(0, obj);
}

void FormatNode::setParam(const QString &name, const QVariant &value)
{
    // 只写参数表（基类加锁 + 校验），不再维护无锁成员镜像
    HalconNode::setParam(name, value);
}

QVariant FormatNode::getParam(const QString &name) const
{
    return HalconNode::getParam(name);
}

QWidget *FormatNode::createParamPanel()
{
    auto *panel = new QWidget();
    auto *layout = new QVBoxLayout(panel);
    layout->addWidget(new QLabel(QStringLiteral("<b>\u683C\u5F0F\u5316</b>")));

    auto *infoLabel = new QLabel(QStringLiteral(
        "\u5C06\u8F93\u5165\u7684 JSON \u6570\u636E\u6309\u6A21\u677F\u683C\u5F0F\u5316\u4E3A\u5B57\u7B26\u4E32\u8F93\u51FA\u3002\n"
        "\u652F\u6301 {fieldName} \u5360\u4F4D\u7B26\u66FF\u6362\uFF0C\u793A\u4F8B\u6A21\u677F:\n"
        "\"OK,{X},{Y},{str}\\r\\n\""
    ));
    infoLabel->setWordWrap(true);
    infoLabel->setStyleSheet("color:gray; font-size:11px;");
    layout->addWidget(infoLabel);

    layout->addWidget(new QLabel(QStringLiteral("\u683C\u5F0F\u6A21\u677F:")));
    m_templateEdit = new QPlainTextEdit();
    m_templateEdit->setObjectName(QStringLiteral("template"));
    m_templateEdit->setPlainText(getParam(QStringLiteral("template")).toString());
    m_templateEdit->setMinimumHeight(80);
    m_templateEdit->setPlaceholderText(QStringLiteral("\u4F8B: OK,{X},{Y},{str}\\r\\n"));
    layout->addWidget(m_templateEdit);

    connect(m_templateEdit, &QPlainTextEdit::textChanged, this, [this]() {
        setParam(QStringLiteral("template"), m_templateEdit->toPlainText());
    });

    layout->addWidget(new QLabel(QStringLiteral("\u8F93\u51FA\u540E\u7F00:")));
    auto *suffixEdit = new QLineEdit();
    suffixEdit->setObjectName(QStringLiteral("outputSuffix"));
    suffixEdit->setText(getParam(QStringLiteral("outputSuffix")).toString());
    suffixEdit->setPlaceholderText(QStringLiteral("\u7A7A\u5219\u4E0D\u8FFD\u52A0"));
    layout->addWidget(suffixEdit);

    connect(suffixEdit, &QLineEdit::editingFinished, this, [this, suffixEdit]() {
        setParam(QStringLiteral("outputSuffix"), suffixEdit->text());
    });

    layout->addStretch();
    return panel;
}

void FormatNode::updateParamPanel(QWidget *panel)
{
    if (!panel) return;
    if (auto *edit = panel->findChild<QPlainTextEdit *>(QStringLiteral("template"))) {
        QSignalBlocker b(edit);
        edit->setPlainText(getParam(QStringLiteral("template")).toString());
    }
    if (auto *suffix = panel->findChild<QLineEdit *>(QStringLiteral("outputSuffix"))) {
        QSignalBlocker b(suffix);
        suffix->setText(getParam(QStringLiteral("outputSuffix")).toString());
    }
}

QJsonObject FormatNode::toJson() const
{
    QJsonObject obj = HalconNode::toJson();
    // 顶层键保留（老读取方兼容），值一律取自参数表（唯一来源）
    obj[QStringLiteral("template")] = QJsonValue::fromVariant(getParam(QStringLiteral("template")));
    obj[QStringLiteral("outputSuffix")] =
        QJsonValue::fromVariant(getParam(QStringLiteral("outputSuffix")));
    return obj;
}

void FormatNode::fromJson(const QJsonObject &json)
{
    HalconNode::fromJson(json);   // template/outputSuffix 由基类从 params 恢复（唯一来源）
    // 兼容更早方案：这两个键曾只存在顶层（无 params 段）。
    // 注意与旧实现逐字对齐：旧代码是无条件 `m_x = json["x"].toString()`，
    // 故"键缺失"时取值是空串（template 空 ⇒ 透传模式），这里也必须无条件赋值，不能改成"缺失则保留默认"。
    if (!json.contains(QStringLiteral("params"))) {
        setParam(QStringLiteral("template"), json.value(QStringLiteral("template")).toString());
        setParam(QStringLiteral("outputSuffix"), json.value(QStringLiteral("outputSuffix")).toString());
    }
}
