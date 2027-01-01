#include "CommEventEditDialogs.h"
#include "WindowGeometryPolicy.h"
#include "ReceiveEvent.h"
#include "SendEvent.h"
#include "BytePackLayout.h"
#include "GlobalTriggerManager.h"
#include "CommunicationNodeBase.h"

#include <QVBoxLayout>
#include <QHBoxLayout>
#include <QFormLayout>
#include <QGroupBox>
#include <QLabel>
#include <QCheckBox>
#include <QComboBox>
#include <QLineEdit>
#include <QPushButton>
#include <QTableWidget>
#include <QHeaderView>
#include <QDialogButtonBox>
#include <QMessageBox>
#include <QShowEvent>
#include <QRegularExpression>
#include <QJsonArray>
#include <QJsonObject>

namespace {
bool readBytePackLayout(QTableWidget *table, int row, BytePackField &field)
{
    static const QRegularExpression decimal(QStringLiteral("^[0-9]+$"));
    int numbers[2] = {};
    for (int column = 0; column < 2; ++column) {
        const auto *item = table->item(row, column);
        const QString text = item ? item->text().trimmed() : QString();
        bool ok = false;
        numbers[column] = text.toInt(&ok, 10);
        if (!ok || !decimal.match(text).hasMatch() || numbers[column] < 0
            || numbers[column] > CommunicationNodeBase::kMaxSendBytes) {
            table->setCurrentCell(row, column);
            QMessageBox::warning(table, QStringLiteral("字段无效"),
                QStringLiteral("第 %1 行%2必须是 0 到 %3 的十进制整数，长度 0 表示按类型自动确定。")
                    .arg(row + 1).arg(column == 0 ? QStringLiteral("偏移") : QStringLiteral("长度"))
                    .arg(CommunicationNodeBase::kMaxSendBytes));
            return false;
        }
    }
    field.offset = numbers[0];
    field.length = numbers[1];
    if (auto *type = qobject_cast<QComboBox *>(table->cellWidget(row, 2)))
        field.dataType = type->currentText();
    if (auto *mode = qobject_cast<QComboBox *>(table->cellWidget(row, 5)))
        field.absoluteOffset = mode->currentData().toBool();
    return true;
}

bool checkBytePackExtent(QTableWidget *table, int row, const BytePackField &field, qsizetype &packetSize)
{
    qsizetype position = 0;
    qsizetype width = 0;
    if (!BytePackSendEvent::resolveFieldLayout(field, packetSize, position, width)) {
        if (row < table->rowCount()) table->setCurrentCell(row, 1);
        QMessageBox::warning(table, QStringLiteral("字段布局无效"),
            QStringLiteral("第 %1 行的定位与有效长度使报文超过 %2 字节，或字段类型/长度无效。\n"
                           "长度 0 按类型取宽度；顺序追加按当前报文长度计算。")
                .arg(row + 1).arg(CommunicationNodeBase::kMaxSendBytes));
        return false;
    }
    packetSize = qMax(packetSize, position + width); // 覆盖前部字节不能缩短已有报文
    return true;
}
}

// ==================== ReceiveEventEditDialog ====================

ReceiveEventEditDialog::ReceiveEventEditDialog(ReceiveEvent *event, QWidget *parent)
    : QDialog(parent), m_event(event)
{
    setWindowTitle(QStringLiteral("编辑接收事件 — %1").arg(event ? event->eventId() : QString()));
    resize(620, 460);
    // 只阻塞父窗口（通信管理），不阻塞主界面
    setWindowModality(Qt::WindowModal);

    auto *root = new QVBoxLayout(this);

    m_enabledCheck = new QCheckBox(QStringLiteral("启用此事件"), this);
    root->addWidget(m_enabledCheck);

    auto *info = new QLabel(this);
    if (m_event) {
        info->setText(QStringLiteral("设备: %1    类型: %2")
                          .arg(m_event->deviceName(),
                               m_event->eventType() == ReceiveEvent::TEXT_PROTOCOL
                                   ? QStringLiteral("文本-协议解析")
                                   : QStringLiteral("字节匹配-协议组装")));
    }
    info->setStyleSheet("color: gray;");
    root->addWidget(info);

    if (auto *tev = qobject_cast<TextProtocolReceiveEvent *>(m_event)) {
        Q_UNUSED(tev)
        auto *gb = new QGroupBox(QStringLiteral("文本解析"), this);
        auto *form = new QFormLayout(gb);
        m_modeCombo = new QComboBox(gb);
        m_modeCombo->addItem(QStringLiteral("分隔符拆分"),
                             int(TextProtocolReceiveEvent::Delimiter));
        m_modeCombo->addItem(QStringLiteral("正则表达式"),
                             int(TextProtocolReceiveEvent::Regex));
        m_delimiterEdit = new QLineEdit(gb);
        m_regexEdit = new QLineEdit(gb);
        m_regexEdit->setPlaceholderText(
            QStringLiteral("如 X(-?\\d+),Y(-?\\d+)；捕获组依次作为字段，无捕获组取整体"));
        form->addRow(QStringLiteral("解析模式"), m_modeCombo);
        form->addRow(QStringLiteral("分隔符"), m_delimiterEdit);
        form->addRow(QStringLiteral("正则"), m_regexEdit);
        root->addWidget(gb);
        connect(m_modeCombo, qOverload<int>(&QComboBox::currentIndexChanged),
                this, &ReceiveEventEditDialog::onModeChanged);
    } else {
        auto *gb = new QGroupBox(QStringLiteral("字节匹配规则（任一规则命中即触发）"), this);
        auto *v = new QVBoxLayout(gb);
        m_rulesTable = new QTableWidget(gb);
        m_rulesTable->setColumnCount(6);
        m_rulesTable->setHorizontalHeaderLabels({ QStringLiteral("偏移"), QStringLiteral("长度"),
                                                  QStringLiteral("类型"), QStringLiteral("字节序"),
                                                  QStringLiteral("比较值"), QStringLiteral("条件") });
        m_rulesTable->horizontalHeader()->setSectionResizeMode(QHeaderView::Stretch);
        m_rulesTable->verticalHeader()->setVisible(false);
        v->addWidget(m_rulesTable);

        auto *btnRow = new QHBoxLayout();
        auto *addBtn = new QPushButton(QStringLiteral("＋添加规则"), gb);
        auto *delBtn = new QPushButton(QStringLiteral("－删除选中"), gb);
        connect(addBtn, &QPushButton::clicked, this, &ReceiveEventEditDialog::onAddRule);
        connect(delBtn, &QPushButton::clicked, this, &ReceiveEventEditDialog::onRemoveRule);
        btnRow->addWidget(addBtn);
        btnRow->addWidget(delBtn);
        btnRow->addStretch();
        v->addLayout(btnRow);
        root->addWidget(gb, 1);
    }

    auto *box = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, this);
    connect(box, &QDialogButtonBox::accepted, this, &ReceiveEventEditDialog::onAccept);
    connect(box, &QDialogButtonBox::rejected, this, &QDialog::reject);
    root->addWidget(box);

    loadFromEvent();
}

void ReceiveEventEditDialog::showEvent(QShowEvent *event)
{
    QDialog::showEvent(event);
    clampDialogToAvailableScreen(this);
}

void ReceiveEventEditDialog::loadFromEvent()
{
    if (!m_event) return;
    m_enabledCheck->setChecked(m_event->enabled());

    if (auto *tev = qobject_cast<TextProtocolReceiveEvent *>(m_event)) {
        const int idx = m_modeCombo->findData(int(tev->parseMode()));
        m_modeCombo->setCurrentIndex(idx >= 0 ? idx : 0);
        m_delimiterEdit->setText(tev->delimiter());
        m_regexEdit->setText(tev->regex());
        onModeChanged();
    } else if (auto *bev = qobject_cast<ByteMatchReceiveEvent *>(m_event)) {
        m_rulesTable->setRowCount(0);
        for (const ByteMatchRule &r : bev->rules()) {
            const int row = m_rulesTable->rowCount();
            m_rulesTable->insertRow(row);
            m_rulesTable->setItem(row, 0, new QTableWidgetItem(QString::number(r.byteOffset)));
            m_rulesTable->setItem(row, 1, new QTableWidgetItem(QString::number(r.byteLength)));
            auto *typeCombo = new QComboBox(m_rulesTable);
            QStringList types{ QStringLiteral("int16"), QStringLiteral("uint16"),
                               QStringLiteral("int32"), QStringLiteral("uint32"),
                               QStringLiteral("int8"), QStringLiteral("uint8"),
                               QStringLiteral("float") };
            if (!types.contains(r.dataType)) types << r.dataType;   // 未知类型原样保留，不被降级成 int16
            typeCombo->addItems(types);
            typeCombo->setCurrentText(r.dataType);
            m_rulesTable->setCellWidget(row, 2, typeCombo);
            auto *orderCombo = new QComboBox(m_rulesTable);
            orderCombo->addItems({ QStringLiteral("ABCD"), QStringLiteral("CDAB"),
                                   QStringLiteral("BADC"), QStringLiteral("DCBA") });
            orderCombo->setCurrentText(r.byteOrder);
            m_rulesTable->setCellWidget(row, 3, orderCombo);
            m_rulesTable->setItem(row, 4, new QTableWidgetItem(QString::number(r.compareValue)));
            auto *condCombo = new QComboBox(m_rulesTable);
            condCombo->addItems({ QStringLiteral("等于"), QStringLiteral("上升沿"),
                                  QStringLiteral("下降沿") });
            condCombo->setCurrentIndex(r.useRisingEdge ? 1 : (r.useFallingEdge ? 2 : 0));
            m_rulesTable->setCellWidget(row, 5, condCombo);
        }
    }
}

void ReceiveEventEditDialog::onModeChanged()
{
    if (!m_modeCombo || !m_delimiterEdit || !m_regexEdit) return;
    const bool isRegex =
        (m_modeCombo->currentData().toInt() == int(TextProtocolReceiveEvent::Regex));
    m_delimiterEdit->setEnabled(!isRegex);
    m_regexEdit->setEnabled(isRegex);
}

void ReceiveEventEditDialog::onAddRule()
{
    if (!m_rulesTable) return;
    const int row = m_rulesTable->rowCount();
    m_rulesTable->insertRow(row);
    m_rulesTable->setItem(row, 0, new QTableWidgetItem(QStringLiteral("0")));
    m_rulesTable->setItem(row, 1, new QTableWidgetItem(QStringLiteral("2")));
    auto *typeCombo = new QComboBox(m_rulesTable);
    typeCombo->addItems({ QStringLiteral("int16"), QStringLiteral("int32"),
                          QStringLiteral("float") });
    m_rulesTable->setCellWidget(row, 2, typeCombo);
    auto *orderCombo = new QComboBox(m_rulesTable);
    orderCombo->addItems({ QStringLiteral("ABCD"), QStringLiteral("CDAB"),
                           QStringLiteral("BADC"), QStringLiteral("DCBA") });
    m_rulesTable->setCellWidget(row, 3, orderCombo);
    m_rulesTable->setItem(row, 4, new QTableWidgetItem(QStringLiteral("0")));
    auto *condCombo = new QComboBox(m_rulesTable);
    condCombo->addItems({ QStringLiteral("等于"), QStringLiteral("上升沿"),
                          QStringLiteral("下降沿") });
    m_rulesTable->setCellWidget(row, 5, condCombo);
}

void ReceiveEventEditDialog::onRemoveRule()
{
    if (!m_rulesTable) return;
    const int row = m_rulesTable->currentRow();
    if (row >= 0)
        m_rulesTable->removeRow(row);
}

void ReceiveEventEditDialog::onAccept()
{
    if (!m_event) { accept(); return; }

    if (auto *tev = qobject_cast<TextProtocolReceiveEvent *>(m_event)) {
        const auto mode =
            static_cast<TextProtocolReceiveEvent::ParseMode>(m_modeCombo->currentData().toInt());
        if (mode == TextProtocolReceiveEvent::Regex) {
            const QString re = m_regexEdit->text().trimmed();
            if (re.isEmpty()) {
                QMessageBox::warning(this, QStringLiteral("正则不能为空"),
                                     QStringLiteral("请填写正则表达式（捕获组作为字段）"));
                return;
            }
            const QRegularExpression probe(re);
            if (!probe.isValid()) {
                QMessageBox::warning(this, QStringLiteral("正则无效"),
                                     QStringLiteral("正则编译失败：%1\n位置 %2")
                                         .arg(probe.errorString())
                                         .arg(probe.patternErrorOffset()));
                return;
            }
            tev->setParseMode(mode);
            tev->setRegex(re);
        } else {
            if (m_delimiterEdit->text().isEmpty()) {
                QMessageBox::warning(this, QStringLiteral("分隔符不能为空"),
                                     QStringLiteral("请填写分隔符（如英文逗号）"));
                return;
            }
            tev->setParseMode(mode);
            tev->setDelimiter(m_delimiterEdit->text());
        }
    } else if (auto *bev = qobject_cast<ByteMatchReceiveEvent *>(m_event)) {
        bev->clearRules();
        for (int r = 0; r < m_rulesTable->rowCount(); ++r) {
            ByteMatchRule rule;
            if (auto *it = m_rulesTable->item(r, 0)) rule.byteOffset = it->text().toInt();
            if (auto *it = m_rulesTable->item(r, 1)) rule.byteLength = qMax(1, it->text().toInt());
            if (auto *c = qobject_cast<QComboBox *>(m_rulesTable->cellWidget(r, 2)))
                rule.dataType = c->currentText();
            if (auto *c = qobject_cast<QComboBox *>(m_rulesTable->cellWidget(r, 3)))
                rule.byteOrder = c->currentText();
            if (auto *it = m_rulesTable->item(r, 4)) rule.compareValue = it->text().toDouble();
            if (auto *c = qobject_cast<QComboBox *>(m_rulesTable->cellWidget(r, 5))) {
                rule.useEquals = (c->currentIndex() == 0);
                rule.useRisingEdge = (c->currentIndex() == 1);
                rule.useFallingEdge = (c->currentIndex() == 2);
            }
            bev->addRule(rule);
        }
    }

    m_event->setEnabled(m_enabledCheck->isChecked());
    accept();
}

// ==================== SendEventEditDialog ====================

SendEventEditDialog::SendEventEditDialog(SendEvent *event, QWidget *parent)
    : QDialog(parent), m_event(event)
{
    setWindowTitle(QStringLiteral("编辑发送事件 — %1").arg(event ? event->eventId() : QString()));
    resize(620, 420);
    // 只阻塞父窗口（通信管理），不阻塞主界面
    setWindowModality(Qt::WindowModal);

    auto *root = new QVBoxLayout(this);

    m_enabledCheck = new QCheckBox(QStringLiteral("启用此事件（每轮结束自动上报）"), this);
    root->addWidget(m_enabledCheck);

    auto *flowForm = new QFormLayout();
    m_flowCombo = new QComboBox(this);
    m_flowCombo->setObjectName(QStringLiteral("sendEventFlow"));
    m_flowCombo->addItem(QStringLiteral("全部流程（兼容旧方案）"), QString());
    for (const QString &name : GlobalTriggerManager::instance()->registeredFlowNames())
        m_flowCombo->addItem(name, name);
    flowForm->addRow(QStringLiteral("自动上报流程"), m_flowCombo);
    root->addLayout(flowForm);

    auto *info = new QLabel(this);
    if (m_event) {
        info->setText(QStringLiteral("设备: %1    类型: %2")
                          .arg(m_event->deviceName(),
                               m_event->sendType() == SendEvent::TEXT_DIRECT
                                   ? QStringLiteral("文本-直接输出")
                                   : QStringLiteral("字节组包")));
    }
    info->setStyleSheet("color: gray;");
    root->addWidget(info);

    if (qobject_cast<TextDirectSendEvent *>(m_event)) {
        auto *gb = new QGroupBox(QStringLiteral("文本模板"), this);
        auto *form = new QFormLayout(gb);
        m_templateEdit = new QLineEdit(gb);
        m_templateEdit->setPlaceholderText(
            QStringLiteral("支持占位符：{模块号.参数名} / {global.变量名}，如 {1.结果},{global.计数}"));
        m_suffixEdit = new QLineEdit(gb);
        m_suffixEdit->setPlaceholderText(QStringLiteral("行尾后缀，如 \\r\\n（可留空）"));
        form->addRow(QStringLiteral("模板"), m_templateEdit);
        form->addRow(QStringLiteral("后缀"), m_suffixEdit);
        auto *hint = new QLabel(QStringLiteral(
            "每轮结束时自动把本轮结果填入占位符后上报；写错的占位符会原样保留便于排查。\n"
            "流程与轮次：{flow.name} / {round.sequence}；算法结果：{round.algorithmPassed}。\n"
            "发送接口返回成功仅表示已入队，不代表本地写入完成或 PLC 已确认；{} 为旧单值模板。"), gb);
        hint->setWordWrap(true);
        hint->setStyleSheet("color: gray; font-size: 11px;");
        form->addRow(hint);
        root->addWidget(gb);
    } else {
        resize(900, 460);
        auto *gb = new QGroupBox(QStringLiteral("字节组包字段"), this);
        auto *v = new QVBoxLayout(gb);
        m_fieldsTable = new QTableWidget(gb);
        m_fieldsTable->setObjectName(QStringLiteral("bytePackFields"));
        m_fieldsTable->setColumnCount(6);
        m_fieldsTable->setHorizontalHeaderLabels({ QStringLiteral("偏移"), QStringLiteral("长度"),
                                                   QStringLiteral("类型"), QStringLiteral("固定值"),
                                                   QStringLiteral("变量键"), QStringLiteral("定位模式") });
        m_fieldsTable->horizontalHeader()->setSectionResizeMode(QHeaderView::Stretch);
        m_fieldsTable->verticalHeader()->setVisible(false);
        v->addWidget(m_fieldsTable);

        auto *btnRow = new QHBoxLayout();
        auto *addBtn = new QPushButton(QStringLiteral("＋添加字段"), gb);
        auto *delBtn = new QPushButton(QStringLiteral("－删除选中"), gb);
        connect(addBtn, &QPushButton::clicked, this, &SendEventEditDialog::onAddField);
        connect(delBtn, &QPushButton::clicked, this, &SendEventEditDialog::onRemoveField);
        btnRow->addWidget(addBtn);
        btnRow->addWidget(delBtn);
        btnRow->addStretch();
        v->addLayout(btnRow);
        auto *hint = new QLabel(QStringLiteral(
            "固定值优先；留空时按变量键取本轮数值，如 7.result / global.count / round.sequence（不带花括号）。\n"
            "未配置变量键仅支持旧的单值发送；轮末上报缺键或非数值时拒绝整包并判 NG。\n"
            "绝对偏移按字节定位，顺序追加忽略偏移；未覆盖位置补零，长度 0 按类型自动确定。"), gb);
        hint->setWordWrap(true);
        v->addWidget(hint);
        root->addWidget(gb, 1);
    }

    auto *box = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, this);
    connect(box, &QDialogButtonBox::accepted, this, &SendEventEditDialog::onAccept);
    connect(box, &QDialogButtonBox::rejected, this, &QDialog::reject);
    root->addWidget(box);

    loadFromEvent();
}

void SendEventEditDialog::showEvent(QShowEvent *event)
{
    QDialog::showEvent(event);
    clampDialogToAvailableScreen(this);
}

void SendEventEditDialog::loadFromEvent()
{
    if (!m_event) return;
    m_enabledCheck->setChecked(m_event->enabled());
    int flowIndex = m_flowCombo->findData(m_event->flowName());
    if (flowIndex < 0) {
        // 绑定暂未注册的流程须原样保留，不能打开编辑窗就变成全流程广播。
        m_flowCombo->addItem(m_event->flowName() + QStringLiteral("（未注册）"), m_event->flowName());
        flowIndex = m_flowCombo->count() - 1;
    }
    m_flowCombo->setCurrentIndex(flowIndex);

    if (auto *tev = qobject_cast<TextDirectSendEvent *>(m_event)) {
        m_templateEdit->setText(tev->templateText());
        m_suffixEdit->setText(tev->suffix());
    } else if (auto *bev = qobject_cast<BytePackSendEvent *>(m_event)) {
        m_fieldsTable->setRowCount(0);
        for (const BytePackField &f : bev->fields()) appendFieldRow(f);
    }
}

void SendEventEditDialog::appendFieldRow(const BytePackField &field)
{
    const int row = m_fieldsTable->rowCount();
    m_fieldsTable->insertRow(row);
    m_fieldsTable->setItem(row, 0, new QTableWidgetItem(QString::number(field.offset)));
    m_fieldsTable->setItem(row, 1, new QTableWidgetItem(QString::number(field.length)));
    auto *typeCombo = new QComboBox(m_fieldsTable);
    QStringList types{QStringLiteral("byte"), QStringLiteral("int16"), QStringLiteral("uint16"),
                      QStringLiteral("int32"), QStringLiteral("uint32"), QStringLiteral("float")};
    if (!types.contains(field.dataType)) types << field.dataType; // 未知类型原样保留，不降级
    typeCombo->addItems(types);
    typeCombo->setCurrentText(field.dataType);
    m_fieldsTable->setCellWidget(row, 2, typeCombo);
    m_fieldsTable->setItem(row, 3, new QTableWidgetItem(
        field.fixedValue.isValid() ? field.fixedValue.toString() : QString()));
    m_fieldsTable->setItem(row, 4, new QTableWidgetItem(field.sourceKey));
    auto *mode = new QComboBox(m_fieldsTable);
    mode->addItem(QStringLiteral("绝对偏移"), true);
    mode->addItem(QStringLiteral("顺序追加"), false);
    mode->setCurrentIndex(mode->findData(field.absoluteOffset));
    m_fieldsTable->setCellWidget(row, 5, mode);
}

void SendEventEditDialog::onAddField()
{
    if (!m_fieldsTable) return;
    qsizetype end = 0;
    for (int row = 0; row < m_fieldsTable->rowCount(); ++row) {
        BytePackField field;
        if (!readBytePackLayout(m_fieldsTable, row, field)
            || !checkBytePackExtent(m_fieldsTable, row, field, end)) return;
    }
    BytePackField field;
    field.absoluteOffset = true;
    field.offset = int(end); // resolveFieldLayout 已保证 end 不超过报文上限
    if (!checkBytePackExtent(m_fieldsTable, m_fieldsTable->rowCount(), field, end)) return;
    auto *bev = qobject_cast<BytePackSendEvent *>(m_event);
    if (bev && bev->property("vfpLayoutVersion").toInt() >= 2) {
        QJsonArray layout;
        for (int row = 0; row < m_fieldsTable->rowCount(); ++row) {
            BytePackField one;
            if (!readBytePackLayout(m_fieldsTable, row, one)) return;
            QJsonObject obj;
            obj[QStringLiteral("offset")] = one.offset;
            obj[QStringLiteral("absoluteOffset")] = one.absoluteOffset;
            obj[QStringLiteral("length")] = one.length;
            obj[QStringLiteral("dataType")] = one.dataType;
            layout.append(obj);
        }
        BytePack::ValidateOptions opt;
        opt.maxPacketBytes = CommunicationNodeBase::kMaxSendBytes;
        opt.policy = BytePack::Policy::Strict;
        const BytePack::LayoutResult checked = BytePack::validateLayout(layout, opt);
        if (!checked.ok && !checked.diagnostics.isEmpty()) {
            const BytePack::Diagnostic &d = checked.diagnostics.first();
            const int row = d.fieldIndex >= 0 ? d.fieldIndex : 0;
            if (row < m_fieldsTable->rowCount())
                m_fieldsTable->setCurrentCell(row, 1);
            QMessageBox::warning(this, QStringLiteral("字段布局无效"),
                QStringLiteral("第 %1 行：%2").arg(row + 1)
                    .arg(BytePack::diagnosticText(d.code)));
            return;
        }
    }
    appendFieldRow(field); // 新建与已加载字段共用类型/模式/变量编辑器
}

void SendEventEditDialog::onRemoveField()
{
    if (!m_fieldsTable) return;
    const int row = m_fieldsTable->currentRow();
    if (row >= 0)
        m_fieldsTable->removeRow(row);
}

void SendEventEditDialog::onAccept()
{
    if (!m_event) { accept(); return; }

    if (auto *tev = qobject_cast<TextDirectSendEvent *>(m_event)) {
        tev->setTemplate(m_templateEdit->text());
        tev->setSuffix(m_suffixEdit->text());
    } else if (auto *bev = qobject_cast<BytePackSendEvent *>(m_event)) {
        QList<BytePackField> fields;
        qsizetype packetSize = 0;
        for (int r = 0; r < m_fieldsTable->rowCount(); ++r) {
            BytePackField f;
            if (!readBytePackLayout(m_fieldsTable, r, f)
                || !checkBytePackExtent(m_fieldsTable, r, f, packetSize)) return;
            if (auto *it = m_fieldsTable->item(r, 4)) f.sourceKey = it->text().trimmed();
            const QString fixedText =
                m_fieldsTable->item(r, 3) ? m_fieldsTable->item(r, 3)->text().trimmed() : QString();
            if (!fixedText.isEmpty()) {
                QByteArray encoded;
                if (!BytePackSendEvent::encodeFieldValue(f.dataType, fixedText, encoded)) {
                    m_fieldsTable->setCurrentCell(r, 3);
                    QMessageBox::warning(this, QStringLiteral("字段无效"),
                        QStringLiteral("第 %1 行固定值不是 %2 类型的有效数值，或超出该类型的取值范围。")
                            .arg(r + 1).arg(f.dataType));
                    return; // 校验全部通过后才替换，不能在失败时留下半份字段配置
                }
                if (f.dataType == QStringLiteral("float")) f.fixedValue = fixedText.toDouble();
                else if (f.dataType.startsWith(QStringLiteral("uint"))) f.fixedValue = fixedText.toUInt();
                else f.fixedValue = fixedText.toInt();
            }
            fields.append(f);
        }
        // OP-010 / ADR-006：按 VM4.4 口径，新配置的字段表必须显式模式且不得重叠、
        // 不得在顺序模式下留一个会被忽略的 offset；长度仍由用户显式给定，短/超宽只提示。
        // 旧事件（无 layoutVersion）继续走 Legacy，冻结夹具与运行时兼容不受影响。
        QJsonArray layoutJson;
        for (const auto &f : fields) {
            QJsonObject one;
            one[QStringLiteral("offset")] = f.offset;
            one[QStringLiteral("absoluteOffset")] = f.absoluteOffset;
            one[QStringLiteral("length")] = f.length;
            one[QStringLiteral("dataType")] = f.dataType;
            layoutJson.append(one);
        }
        BytePack::ValidateOptions opt;
        opt.maxPacketBytes = CommunicationNodeBase::kMaxSendBytes;
        opt.policy = bev->property("vfpLayoutVersion").toInt() >= 2
                         ? BytePack::Policy::Strict : BytePack::Policy::Legacy;
        const BytePack::LayoutResult checked = BytePack::validateLayout(layoutJson, opt);
        if (!checked.ok && !checked.diagnostics.isEmpty()) {
            const BytePack::Diagnostic &d = checked.diagnostics.first();
            const int row = d.fieldIndex >= 0 ? d.fieldIndex : 0;
            if (row < m_fieldsTable->rowCount())
                m_fieldsTable->setCurrentCell(row, 1);
            QMessageBox::warning(this, QStringLiteral("字段布局无效"),
                QStringLiteral("第 %1 行：%2").arg(row + 1)
                    .arg(BytePack::diagnosticText(d.code)));
            return;   // 校验不通过不写回字段，对话框保持 Rejected
        }
        bev->setProperty("vfpLayoutVersion", opt.policy == BytePack::Policy::Strict ? 2 : 1);
        bev->clearFields();
        for (const auto &field : fields) bev->addField(field);
    }

    m_event->setEnabled(m_enabledCheck->isChecked());
    m_event->setFlowName(m_flowCombo->currentData().toString());
    accept();
}
