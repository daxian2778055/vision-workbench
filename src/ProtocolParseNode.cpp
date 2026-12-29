#include "ProtocolParseNode.h"
#include "DataObject.h"
#include "Port.h"
#include "PortDataType.h"
#include <QVBoxLayout>
#include <QHBoxLayout>
#include <QLabel>
#include <QPushButton>
#include <QHeaderView>
#include <QSignalBlocker>
#include <QJsonDocument>
#include <QJsonArray>
#include <QJsonObject>
#include <QSet>
#include <limits>
#include <cmath>

namespace {

/// 字段定义列表在参数表里的存放形态：QVariantList<QVariantMap{name,type,index}>。
/// 下面两个转换是它与 QList<ParseFieldDef> 之间的唯一桥（读写两侧都走这里，格式只有一个来源）。
struct ParsedFieldIndex {
    int value = 0;
    bool valid = false;
};

/// 索引只接受明确的非负整数。QVariant::toInt() 会把 "abc"、缺失值变成 0，
/// 也会把 1.5 截成 1；这两种“修正”都可能让错误报文配置静默指向另一分段。
ParsedFieldIndex parseFieldIndex(const QVariant &raw)
{
    ParsedFieldIndex parsed;
    if (!raw.isValid() || raw.isNull())
        return parsed;

    bool ok = false;
    const int typeId = raw.metaType().id();
    if (typeId == QMetaType::QString) {
        const int value = raw.toString().toInt(&ok, 10);
        if (ok && value >= 0) {
            parsed.value = value;
            parsed.valid = true;
        }
        return parsed;
    }
    if (typeId == QMetaType::Double || typeId == QMetaType::Float) {
        const double value = raw.toDouble(&ok);
        if (!ok || !std::isfinite(value) || value < 0.0
            || value > static_cast<double>((std::numeric_limits<int>::max)())
            || std::floor(value) != value) {
            return parsed;
        }
        parsed.value = static_cast<int>(value);
        parsed.valid = true;
        return parsed;
    }
    if (typeId == QMetaType::Bool)
        return parsed;

    const qlonglong value = raw.toLongLong(&ok);
    if (ok && value >= 0 && value <= (std::numeric_limits<int>::max)()) {
        parsed.value = static_cast<int>(value);
        parsed.valid = true;
    }
    return parsed;
}

QVariantList fieldsToVariantList(const QList<ParseFieldDef> &fields)
{
    QVariantList list;
    list.reserve(fields.size());
    for (const ParseFieldDef &f : fields) {
        QVariantMap m;
        m.insert(QStringLiteral("name"), f.name);
        m.insert(QStringLiteral("type"), f.type);
        // 合法索引统一保存为 int（包括面板输入的 "1"），维持旧读取方兼容；
        // 非法值原样保留，便于用户修正，并让加载/执行校验能指出具体错误。
        m.insert(QStringLiteral("index"), f.indexValid ? QVariant(f.index) : f.rawIndex);
        list.append(m);
    }
    return list;
}

QList<ParseFieldDef> variantListToFields(const QVariantList &list)
{
    QList<ParseFieldDef> fields;
    fields.reserve(list.size());
    for (const QVariant &v : list) {
        const QVariantMap m = v.toMap();
        ParseFieldDef f;
        f.name = m.value(QStringLiteral("name")).toString();
        // 注意：QVariant::toString() 无默认值重载（QJsonValue 才有）。
        // 用 isValid 判定与旧的 `QJsonValue::toString("string")` 语义一致：
        // 键缺失/非字符串 ⇒ "string"；键存在且显式为空串 ⇒ 保持空串。
        const QVariant typeVar = m.value(QStringLiteral("type"));
        f.type = typeVar.isValid() ? typeVar.toString() : QStringLiteral("string");
        f.rawIndex = m.value(QStringLiteral("index"));
        const ParsedFieldIndex index = parseFieldIndex(f.rawIndex);
        f.index = index.value;
        f.indexValid = index.valid;
        fields.append(f);
    }
    return fields;
}

/// 默认字段定义（与旧 init() 的初值一致）
QVariantList defaultFieldDefs()
{
    ParseFieldDef d;
    d.name = QStringLiteral("Field_0");
    d.type = QStringLiteral("string");
    d.index = 0;
    return fieldsToVariantList({d});
}

} // namespace

ProtocolParseNode::ProtocolParseNode(QObject *parent)
    : HalconNode(parent)
{
    setName(QStringLiteral("\u534F\u8BAE\u89E3\u6790"));
    m_type = IMAGE_PROCESSING;
}

void ProtocolParseNode::init()
{
    addInputPort(QStringLiteral("\u539F\u59CB\u6570\u636E"), PortDataType::String);
    addOutputPort(QStringLiteral("\u89E3\u6790\u7ED3\u679C"), PortDataType::String);

    m_params[QStringLiteral("delimiter")] = QStringLiteral(",");
    m_params[QStringLiteral("fieldDefs")] = defaultFieldDefs();   // 默认一个字段（与旧 init 一致）
    // fieldDefs 是列表型参数（QVariantList<QVariantMap{name,type,index}>）：
    // 归一化只校验顶层形态并保留元素原值（非法索引留给执行期共享校验拒绝）；
    // 登记后 setParam/序列化/帮助显示都走同一条 ParamSpec 契约。
    registerParams({makeStringParam(QStringLiteral("delimiter"), QStringLiteral(","),
                                    QStringLiteral("分隔符")),
                    makeVariantListParam(QStringLiteral("fieldDefs"), defaultFieldDefs(),
                                         QStringLiteral("字段定义"))});
    setParamTooltip(QStringLiteral("delimiter"),
                    QStringLiteral("字段分隔符，按它把原始报文切成多段"));
    setParamTooltip(QStringLiteral("fieldDefs"),
                    QStringLiteral("字段定义列表：每项含字段名、类型与取值序号"));
}

bool ProtocolParseNode::process()
{
    // W-2：空载不得绿灯——结果必须由「原始数据」端口算出，统一走基类数据端口契约
    return processDataOutputs();
}

QString ProtocolParseNode::validateFieldDefinitions(const QList<ParseFieldDef> &fields,
                                                    bool delimiterEmpty) const
{
    QStringList errors;
    if (delimiterEmpty)
        errors.append(QStringLiteral("分隔符不能为空"));
    if (fields.isEmpty())
        errors.append(QStringLiteral("至少需要一个字段定义"));

    QSet<QString> fieldNames;
    for (const ParseFieldDef &field : fields) {
        if (field.name.trimmed().isEmpty()) {
            errors.append(QStringLiteral("存在空字段名"));
            continue;
        }
        if (fieldNames.contains(field.name)) {
            errors.append(QStringLiteral("字段名“%1”重复").arg(field.name));
            continue;
        }
        fieldNames.insert(field.name);

        if (!field.indexValid || field.index < 0) {
            errors.append(QStringLiteral("字段“%1”的索引“%2”不是明确的非负整数")
                              .arg(field.name, field.rawIndex.toString()));
        }
        if (field.type != QStringLiteral("int")
            && field.type != QStringLiteral("float")
            && field.type != QStringLiteral("string")) {
            errors.append(QStringLiteral("字段“%1”的类型“%2”不受支持")
                              .arg(field.name, field.type));
        }
    }
    return errors.join(QStringLiteral("；"));
}

void ProtocolParseNode::showConfigError(const QString &error)
{
    if (!m_configStatus)
        return;
    m_configStatus->setText(error.isEmpty() ? QString() : error);
    m_configStatus->setVisible(!error.isEmpty());
    m_configStatus->setToolTip(error);
}

void ProtocolParseNode::run(bool /*autoSwitch*/)
{
    // 直接 run() 不经过 process() 的每轮清场：先作废上一轮原因。
    invalidateRoundReasonFields();
    // 参数唯一来源：本轮各取一次（局部快照）。列表读到的是 QVariant 值拷贝，
    // 界面线程重建字段表只会替换参数值、不会就地改这个快照 —— 不存在"迭代中被 clear"的崩溃面。
    const QString delimiter = getParam(QStringLiteral("delimiter")).toString();
    const QList<ParseFieldDef> fields =
        variantListToFields(getParam(QStringLiteral("fieldDefs")).toList());

    QString inputStr;
    auto inputData = getInputData(0);
    if (inputData) {
        inputStr = inputData->primaryValue().toString();   // B1：测量结果也参与解析
    }
    if (inputStr.isEmpty()) {
        inputStr = m_params.value(QStringLiteral("lastInput")).toString();
    }
    if (inputStr.isEmpty()) return;

    // 配置级错误先于 split/索引访问收集，避免空分隔符的隐式行为，
    // 也避免非法索引被当成 0 后访问错误分段。
    QStringList errors;
    const QString configError = validateFieldDefinitions(fields, delimiter.isEmpty());
    if (!configError.isEmpty())
        errors.append(configError);

    // 构建 JSON 输出。字段缺失、索引越界和数值格式错误都必须显式失败：
    // 补 0 会把“报文不完整/协议不匹配”伪装成真实测量值并继续驱动下游。
    QJsonObject jsonOut;
    if (errors.isEmpty()) {
        const QStringList parts = inputStr.split(delimiter, Qt::SkipEmptyParts);
        for (const auto &field : fields) {
            if (field.index >= parts.size()) {
                errors.append(QStringLiteral("字段“%1”索引 %2 超出实际分段数 %3")
                                  .arg(field.name).arg(field.index).arg(parts.size()));
                continue;
            }

            const QString raw = parts[field.index].trimmed();
            if (field.type == QStringLiteral("int")) {
                bool ok = false;
                const int value = raw.toInt(&ok);
                if (!ok) {
                    errors.append(QStringLiteral("整数字段“%1”的内容“%2”无法解析")
                                      .arg(field.name, raw));
                    continue;
                }
                jsonOut[field.name] = value;
            } else if (field.type == QStringLiteral("float")) {
                bool ok = false;
                const double value = raw.toDouble(&ok);
                if (!ok || !std::isfinite(value)) {
                    errors.append(QStringLiteral("浮点字段“%1”的内容“%2”无法解析")
                                      .arg(field.name, raw));
                    continue;
                }
                jsonOut[field.name] = value;
            } else if (field.type == QStringLiteral("string")) {
                jsonOut[field.name] = raw;
            }
        }
    }
    if (!errors.isEmpty()) {
        m_params[QStringLiteral("lastError")] = errors.join(QStringLiteral("；"));
        m_params[QStringLiteral("moduleStatus")] = false;
        // 直接 run() 失败轮也不得残留上一轮解析结果
        setOutputData(0, QSharedPointer<DataObject>());
        return;
    }

    QString jsonStr = QString::fromUtf8(QJsonDocument(jsonOut).toJson(QJsonDocument::Compact));

    auto obj = QSharedPointer<DataObject>::create();
    obj->setData(QVariant(jsonStr));
    setOutputData(0, obj);
    m_params[QStringLiteral("moduleStatus")] = true;
}

QVariant ProtocolParseNode::getParam(const QString &name) const
{
    return HalconNode::getParam(name);
}

QWidget *ProtocolParseNode::createParamPanel()
{
    auto *panel = new QWidget();
    auto *layout = new QVBoxLayout(panel);
    layout->addWidget(new QLabel(QStringLiteral("<b>\u534F\u8BAE\u89E3\u6790</b>")));

    // 说明
    auto *infoLabel = new QLabel(QStringLiteral(
        "\u6309\u5206\u9694\u7B26\u62C6\u5206\u5B57\u7B26\u4E32\uFF0C\u5C06\u5404\u5B57\u6BB5\u7EC4\u88C5\u4E3A JSON \u8F93\u51FA\u3002\n"
        "\u793A\u4F8B: \u8F93\u5165 \"100,3.14,OK\" \u2192 \u8F93\u51FA {\"X\":100,\"Y\":3.14,\"str\":\"OK\"}"
    ));
    infoLabel->setWordWrap(true);
    infoLabel->setStyleSheet("color:gray; font-size:11px;");
    layout->addWidget(infoLabel);

    // 分隔符
    layout->addWidget(new QLabel(QStringLiteral("\u5206\u9694\u7B26:")));
    m_delimiterEdit = new QLineEdit();
    m_delimiterEdit->setObjectName(QStringLiteral("delimiter"));
    m_delimiterEdit->setText(getParam(QStringLiteral("delimiter")).toString());
    m_delimiterEdit->setPlaceholderText(QStringLiteral("\u9ED8\u8BA4\u9017\u53F7 ,"));
    layout->addWidget(m_delimiterEdit);

    connect(m_delimiterEdit, &QLineEdit::editingFinished, this, [this]() {
        // 空值必须如实进入配置并在执行时失败；静默改回逗号会让按其他分隔符
        // 设计的报文被错误拆分，甚至可能取到看似合法的错误字段。
        const QString delimiter = m_delimiterEdit->text();
        setParam(QStringLiteral("delimiter"), delimiter);
        showConfigError(delimiter.isEmpty()
                            ? QStringLiteral("分隔符不能为空") : QString());
    });

    // 字段定义表
    layout->addWidget(new QLabel(QStringLiteral("<b>\u5B57\u6BB5\u5B9A\u4E49</b>")));
    m_fieldTable = new QTableWidget();
    m_fieldTable->setObjectName(QStringLiteral("fieldDefs"));
    m_fieldTable->setColumnCount(3);
    m_fieldTable->setHorizontalHeaderLabels({
        QStringLiteral("\u5B57\u6BB5\u540D"),
        QStringLiteral("\u7C7B\u578B"),
        QStringLiteral("\u7D22\u5F15")
    });
    m_fieldTable->horizontalHeader()->setStretchLastSection(true);
    m_fieldTable->setSelectionBehavior(QAbstractItemView::SelectRows);
    m_fieldTable->setMinimumHeight(120);
    layout->addWidget(m_fieldTable);

    auto *btnLayout = new QHBoxLayout();
    auto *addFieldBtn = new QPushButton(QStringLiteral("\u6DFB\u52A0\u5B57\u6BB5"));
    auto *removeFieldBtn = new QPushButton(QStringLiteral("\u5220\u9664"));
    auto *applyBtn = new QPushButton(QStringLiteral("\u5E94\u7528"));
    btnLayout->addWidget(addFieldBtn);
    btnLayout->addWidget(removeFieldBtn);
    btnLayout->addStretch();
    btnLayout->addWidget(applyBtn);
    layout->addLayout(btnLayout);

    m_configStatus = new QLabel();
    m_configStatus->setObjectName(QStringLiteral("parseConfigStatus"));
    m_configStatus->setWordWrap(true);
    m_configStatus->setStyleSheet(QStringLiteral("color: #b00020; font-size: 11px;"));
    m_configStatus->setTextInteractionFlags(Qt::TextSelectableByMouse);
    m_configStatus->setVisible(false);
    layout->addWidget(m_configStatus);

    refreshFieldTable();

    // 添加字段
    connect(addFieldBtn, &QPushButton::clicked, this, [this]() {
        int row = m_fieldTable->rowCount();
        m_fieldTable->insertRow(row);
        m_fieldTable->setItem(row, 0, new QTableWidgetItem(QStringLiteral("Field_%1").arg(row)));
        auto *typeCombo = new QComboBox();
        typeCombo->addItems({
            QStringLiteral("string"),
            QStringLiteral("int"),
            QStringLiteral("float")
        });
        m_fieldTable->setCellWidget(row, 1, typeCombo);
        m_fieldTable->setItem(row, 2, new QTableWidgetItem(QString::number(row)));
    });

    // 删除字段
    connect(removeFieldBtn, &QPushButton::clicked, this, [this]() {
        int row = m_fieldTable->currentRow();
        if (row >= 0) m_fieldTable->removeRow(row);
    });

    // 应用
    connect(applyBtn, &QPushButton::clicked, this, [this]() {
        rebuildFieldsFromTable();
    });

    layout->addStretch();
    return panel;
}

void ProtocolParseNode::refreshFieldTable()
{
    if (!m_fieldTable) return;
    const QVariantList storedDefs = getParam(QStringLiteral("fieldDefs")).toList();
    m_panelFieldDefs = storedDefs;
    m_fieldTable->setRowCount(0);
    const QList<ParseFieldDef> fields = variantListToFields(storedDefs);
    for (const auto &f : fields) {
        int row = m_fieldTable->rowCount();
        m_fieldTable->insertRow(row);
        m_fieldTable->setItem(row, 0, new QTableWidgetItem(f.name));
        auto *typeCombo = new QComboBox();
        typeCombo->addItems({QStringLiteral("string"), QStringLiteral("int"), QStringLiteral("float")});
        int typeIdx = 0;
        if (f.type == QStringLiteral("int")) typeIdx = 1;
        else if (f.type == QStringLiteral("float")) typeIdx = 2;
        typeCombo->setCurrentIndex(typeIdx);
        m_fieldTable->setCellWidget(row, 1, typeCombo);
        const QString indexText = f.indexValid
            ? QString::number(f.index) : f.rawIndex.toString();
        m_fieldTable->setItem(row, 2, new QTableWidgetItem(indexText));
    }
    showConfigError(validateFieldDefinitions(fields, getParam(QStringLiteral("delimiter")).toString().isEmpty()));
}

void ProtocolParseNode::rebuildFieldsFromTable()
{
    QList<ParseFieldDef> fields;
    if (m_fieldTable) {
        for (int row = 0; row < m_fieldTable->rowCount(); ++row) {
            ParseFieldDef f;
            auto *nameItem = m_fieldTable->item(row, 0);
            f.name = nameItem ? nameItem->text() : QStringLiteral("Field_%1").arg(row);
            auto *typeCombo = qobject_cast<QComboBox *>(m_fieldTable->cellWidget(row, 1));
            f.type = typeCombo ? typeCombo->currentText() : QStringLiteral("string");
            auto *idxItem = m_fieldTable->item(row, 2);
            // 缺失的索引单元格保留为无效值，不能用行号或 0 代替；
            // 非法文本也原样写入，修正前执行会失败且不发布 JSON。
            f.rawIndex = idxItem ? QVariant(idxItem->text()) : QVariant();
            const ParsedFieldIndex index = parseFieldIndex(f.rawIndex);
            f.index = index.value;
            f.indexValid = index.valid;
            fields.append(f);
        }
    }

    // 空表是明确的无效配置，不再自动补一个默认字段掩盖用户的删除操作。
    // 写回参数表（唯一来源）——执行线程读到的是值拷贝，看不到这里的中间状态。
    const QVariantList stored = fieldsToVariantList(fields);
    setParam(QStringLiteral("fieldDefs"), stored);
    m_panelFieldDefs = stored;
    showConfigError(validateFieldDefinitions(
        fields, getParam(QStringLiteral("delimiter")).toString().isEmpty()));
}

void ProtocolParseNode::updateParamPanel(QWidget *panel)
{
    if (!panel) return;
    if (auto *edit = panel->findChild<QLineEdit *>(QStringLiteral("delimiter"))) {
        QSignalBlocker b(edit);
        edit->setText(getParam(QStringLiteral("delimiter")).toString());
    }
    const QVariantList storedDefs = getParam(QStringLiteral("fieldDefs")).toList();
    if (m_fieldTable && storedDefs != m_panelFieldDefs) {
        // 只有参数表被外部改变（加载、取消回滚、恢复默认等）才重建表格。
        // 执行结果刷新时配置未变，不能清掉尚未点击“应用”的编辑内容。
        refreshFieldTable();
    }
}

QJsonObject ProtocolParseNode::toJson() const
{
    QJsonObject obj = HalconNode::toJson();
    // 顶层键保留（老读取方兼容），值一律取自参数表（唯一来源）；
    // 列表参数在参数表里就是 QVariantList<QVariantMap>，fromVariant 直接给出同形的 JSON 数组。
    obj[QStringLiteral("delimiter")] = QJsonValue::fromVariant(getParam(QStringLiteral("delimiter")));
    obj[QStringLiteral("fieldDefs")] = QJsonValue::fromVariant(getParam(QStringLiteral("fieldDefs")));
    return obj;
}

void ProtocolParseNode::fromJson(const QJsonObject &json)
{
    HalconNode::fromJson(json);   // delimiter/fieldDefs 由基类从 params 恢复（唯一来源）
    // 兼容更早方案：两个键曾只存在顶层（无 params 段）。语义与旧实现逐字对齐：
    //  · delimiter：旧代码 `.toString(QStringLiteral(","))` → 键缺失或非字符串 ⇒ ","
    //    （用 isString 判定，以保住"键存在且显式为空串"这一情况的原语义）
    //  · fieldDefs：旧代码无条件"清空后重建" → 缺失或空数组 ⇒ 重置为默认单字段（不是保留原值）
    if (!json.contains(QStringLiteral("params"))) {
        const QJsonValue dv = json.value(QStringLiteral("delimiter"));
        setParam(QStringLiteral("delimiter"), dv.isString() ? dv.toString() : QStringLiteral(","));

        QVariantList list;
        const QJsonArray fieldsArr = json.value(QStringLiteral("fieldDefs")).toArray();
        for (const auto &v : fieldsArr) {
            const QJsonObject fo = v.toObject();
            QVariantMap m;
            m.insert(QStringLiteral("name"), fo[QStringLiteral("name")].toString());
            m.insert(QStringLiteral("type"),
                     fo[QStringLiteral("type")].toString(QStringLiteral("string")));
            // 保留 QJsonValue 原始形态；缺失/非法索引由共享校验明确拒绝，
            // 不能在旧顶层兼容入口提前转成 0。
            m.insert(QStringLiteral("index"), fo.value(QStringLiteral("index")).toVariant());
            list.append(m);
        }
        if (list.isEmpty())
            list = defaultFieldDefs();
        setParam(QStringLiteral("fieldDefs"), list);
    }
}
