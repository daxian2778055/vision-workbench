#include <QtTest>

#include <QJsonArray>

#include "GraphDocument.h"
#include "ParamSpec.h"
#include "NodeDescriptor.h"
#include "FlowExecutionEnums.h"
#include "FlowRunContext.h"

class DomainContractTest : public QObject
{
    Q_OBJECT

private slots:
    void testDomainHeadersBuildWithoutCore();
    void testParamSpecAndNodeDescriptorShareValues();
    void testParamNormalizationMatrix();
    void testGraphDocumentRemainsValid();
};

void DomainContractTest::testDomainHeadersBuildWithoutCore()
{
    FlowRunContext context;
    QCOMPARE(context.state(), ExecutionState::Idle);
    context.requestStop();
    QCOMPARE(context.state(), ExecutionState::Stopped);
}

void DomainContractTest::testParamSpecAndNodeDescriptorShareValues()
{
    ParamSpec spec = makeDoubleParam(QStringLiteral("threshold"), 128.0, 0.0, 255.0,
                                     QStringLiteral("阈值"), QStringLiteral("px"));
    QCOMPARE(normalizeParamValue(spec, 300.0).toDouble(), 255.0);
    QCOMPARE(normalizeParamValue(spec, QStringLiteral("NaN")).toDouble(), 128.0);

    NodeDescriptor descriptor;
    descriptor.params.append(spec);
    QCOMPARE(descriptor.params.size(), 1);
    QCOMPARE(descriptor.params.constFirst().unit, QStringLiteral("px"));
}

void DomainContractTest::testParamNormalizationMatrix()
{
    // 加载期参数校验：非法值必须回退默认，越界必须夹取，绝不静默变成别的合法值。
    ParamSpec intSpec;
    intSpec.name = QStringLiteral("i");
    intSpec.type = ParamType::Int;
    intSpec.defaultValue = 7;
    intSpec.minValue = 0;
    intSpec.maxValue = 10;
    intSpec.hasRange = true;
    QCOMPARE(normalizeParamValue(intSpec, 5).toInt(), 5);
    QCOMPARE(normalizeParamValue(intSpec, -3).toInt(), 0);
    QCOMPARE(normalizeParamValue(intSpec, 99).toInt(), 10);
    QCOMPARE(normalizeParamValue(intSpec, QStringLiteral("abc")).toInt(), 7);
    QCOMPARE(normalizeParamValue(intSpec, QStringLiteral("3")).toInt(), 3);
    // 范围本身非法（min>max）时不夹取，保留解析值而不是硬塞默认
    intSpec.minValue = 10;
    intSpec.maxValue = 0;
    QCOMPARE(normalizeParamValue(intSpec, 99).toInt(), 99);

    ParamSpec doubleSpec;
    doubleSpec.name = QStringLiteral("d");
    doubleSpec.type = ParamType::Double;
    doubleSpec.defaultValue = 1.5;
    doubleSpec.minValue = 0.0;
    doubleSpec.maxValue = 1.0;
    doubleSpec.hasRange = true;
    QCOMPARE(normalizeParamValue(doubleSpec, 2.0).toDouble(), 1.0);
    QCOMPARE(normalizeParamValue(doubleSpec, -1.0).toDouble(), 0.0);
    QCOMPARE(normalizeParamValue(doubleSpec, qQNaN()).toDouble(), 1.5);
    QCOMPARE(normalizeParamValue(doubleSpec, qInf()).toDouble(), 1.5);
    // 默认值本身非有限：不能把 NaN/Inf 当默认放行
    doubleSpec.defaultValue = qInf();
    QVERIFY(!normalizeParamValue(doubleSpec, qQNaN()).isValid());

    ParamSpec boolSpec;
    boolSpec.name = QStringLiteral("b");
    boolSpec.type = ParamType::Bool;
    boolSpec.defaultValue = true;
    QCOMPARE(normalizeParamValue(boolSpec, false).toBool(), false);
    QCOMPARE(normalizeParamValue(boolSpec, QStringLiteral("0")).toBool(), false);
    QCOMPARE(normalizeParamValue(boolSpec, QStringLiteral(" TRUE ")).toBool(), true);
    QCOMPARE(normalizeParamValue(boolSpec, QStringLiteral("yes")).toBool(), true);   // 回退默认
    QCOMPARE(normalizeParamValue(boolSpec, 1.0).toBool(), true);
    QCOMPARE(normalizeParamValue(boolSpec, 2.0).toBool(), true);                      // 回退默认

    ParamSpec enumSpec;
    enumSpec.name = QStringLiteral("e");
    enumSpec.type = ParamType::Enum;
    enumSpec.defaultValue = 0;
    enumSpec.enumValues = QStringList{QStringLiteral("a"), QStringLiteral("b")};
    QCOMPARE(normalizeParamValue(enumSpec, 1).toInt(), 1);
    QCOMPARE(normalizeParamValue(enumSpec, 5).toInt(), 0);    // 越界回退
    QCOMPARE(normalizeParamValue(enumSpec, -1).toInt(), 0);   // 负数回退
    QCOMPARE(normalizeParamValue(enumSpec, QStringLiteral("x")).toInt(), 0);

    ParamSpec mapped;
    mapped.name = QStringLiteral("order");
    mapped.type = ParamType::Enum;
    mapped.defaultValue = QStringLiteral("asc");
    mapped.enumValues = {QStringLiteral("升序"), QStringLiteral("降序")};
    mapped.enumData = {QStringLiteral("asc"), QStringLiteral("desc")};
    QVERIFY(enumUsesExplicitData(mapped));
    QCOMPARE(normalizeParamValue(mapped, QStringLiteral("desc")).toString(), QStringLiteral("desc"));
    QCOMPARE(normalizeParamValue(mapped, 1).toString(), QStringLiteral("desc"));  // 旧索引输入兼容
    QCOMPARE(normalizeParamValue(mapped, 9).toString(), QStringLiteral("asc"));
    QCOMPARE(normalizeParamValue(mapped, QStringLiteral("sideways")).toString(), QStringLiteral("asc"));
    QCOMPARE(enumIndexForValue(mapped, QStringLiteral("desc")), 1);
    QCOMPARE(enumIndexForValue(mapped, 0), 0);
    QCOMPARE(enumValueAtIndex(mapped, 1).toString(), QStringLiteral("desc"));

    // 默认值也允许旧索引；归一化后输出显式存储值，避免两种表示混存。
    mapped.defaultValue = 0;
    QCOMPARE(normalizeParamValue(mapped, QVariant()).toString(), QStringLiteral("asc"));

    // 映射长度不一致属于无效描述：不能让第 i 项取到不存在的数据，退回索引语义。
    mapped.enumData = {QStringLiteral("asc")};
    QVERIFY(!enumUsesExplicitData(mapped));
    QCOMPARE(normalizeParamValue(mapped, 1).toInt(), 1);

    // 列表型：只校验顶层形态，元素原样保留（含非法/缺失 index）；空列表是合法形态，
    // 是否允许为空由使用方在执行期判定（ProtocolParseNode 要求“至少一个字段”）。
    ParamSpec listSpec;
    listSpec.name = QStringLiteral("items");
    listSpec.type = ParamType::VariantList;
    const QVariantList listDefault = {
        QVariantMap{{QStringLiteral("name"), QStringLiteral("a")},
                    {QStringLiteral("type"), QStringLiteral("string")},
                    {QStringLiteral("index"), 0}}};
    listSpec.defaultValue = listDefault;

    const QVariantList rawList = {
        QVariantMap{{QStringLiteral("name"), QStringLiteral("x")},
                    {QStringLiteral("type"), QStringLiteral("int")},
                    {QStringLiteral("index"), QStringLiteral("abc")}},
        QVariantMap{{QStringLiteral("name"), QStringLiteral("y")},
                    {QStringLiteral("type"), QStringLiteral("float")}}};
    const QVariant normalizedList = normalizeParamValue(listSpec, rawList);
    QCOMPARE(normalizedList.toList().size(), 2);
    QCOMPARE(normalizedList.toList().first().toMap()
                 .value(QStringLiteral("index")).toString(),
             QStringLiteral("abc"));   // 非法索引原值保留，执行期负责拒绝
    QVERIFY(!normalizedList.toList().at(1).toMap().contains(QStringLiteral("index")));
    QVERIFY(normalizeParamValue(listSpec, QStringLiteral("not-a-list")).toList() == listDefault);
    QVERIFY(normalizeParamValue(listSpec, 42).toList() == listDefault);
    QVERIFY(normalizeParamValue(listSpec, QVariantList{}).isValid());
    QCOMPARE(normalizeParamValue(listSpec, QVariantList{}).toList().size(), 0);
    const QJsonArray jsonList = QJsonArray::fromVariantList(rawList);
    QCOMPARE(normalizeParamValue(listSpec, jsonList).toList().size(), 2);
    // 默认值本身不是列表：非法输入不得被“修”成空列表
    listSpec.defaultValue = QStringLiteral("bad-default");
    QVERIFY(!normalizeParamValue(listSpec, QStringLiteral("not-a-list")).isValid());
}

void DomainContractTest::testGraphDocumentRemainsValid()
{
    vfp::domain::GraphDocument document;
    document.flowName = QStringLiteral("domain-contract");

    vfp::domain::GraphNode node;
    node.uid = vfp::domain::makeNodeUid();
    node.moduleId = 1;
    node.typeId = QStringLiteral("OpencvThresholdNode");
    document.nodes.append(node);

    vfp::domain::ValidateConfig config;
    config.requireUniqueModuleId = true;
    config.allowCycle = false;
    config.isKnownTypeId = [](const QString &id) {
        return id == QStringLiteral("OpencvThresholdNode");
    };

    QVERIFY(vfp::domain::isValid(document, config));
}

QTEST_APPLESS_MAIN(DomainContractTest)
#include "domain_contract_test.moc"
