#include <QtTest>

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
