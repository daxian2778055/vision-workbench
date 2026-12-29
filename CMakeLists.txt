cmake_minimum_required(VERSION 3.16)
project(VisionFlowPlatform VERSION 1.2.3)

# ---------------------------------------------------------------
# 版本信息注入（#520）：程序内「关于」框与包内自识别要能说清"装的是哪一版"。
# 版本号来自上面的 project(VERSION)。提交短哈希与日期有两条产出路径：
#   ① configure 期 bootstrap（本段 configure_file）——让"只 configure 不构建"的场景也有头；
#   ② 构建期刷新（下方 vfp_version_header 目标，见 cmake/RefreshVersionHeader.cmake）
#      ——**每次构建**重取 git 短哈希与日期。
# 为什么必须有 ②：configure_file 只在 configure 时求值，而 ci.ps1 默认**复用既有配置**
# （日志里的 "reusing existing configuration in build"，只有 -Clean 才重配），
# 于是"提交了代码 → 增量重编 → 打包"会嵌进上一次 configure 时的提交（2026-10-23 复核
# P1-3 实测：Version.h 写 ce6968a 而 HEAD 已是 24b8127）。
# 生成物：<build>/generated/Version.h（模板见 cmake/Version.h.in），勿手改。
# ---------------------------------------------------------------
set(VFP_GIT_HASH "unknown")
find_package(Git QUIET)
if(GIT_FOUND)
    execute_process(
        COMMAND "${GIT_EXECUTABLE}" -C "${CMAKE_CURRENT_SOURCE_DIR}" rev-parse --short HEAD
        OUTPUT_VARIABLE VFP_GIT_HASH
        OUTPUT_STRIP_TRAILING_WHITESPACE
        ERROR_QUIET
        RESULT_VARIABLE _vfp_git_rc)
    if(NOT _vfp_git_rc EQUAL 0)
        set(VFP_GIT_HASH "unknown")
    endif()
endif()
# OP-080：可复现构建日期。优先 SOURCE_DATE_EPOCH（CMake string(TIMESTAMP) 原生支持）；
# 否则取 HEAD 提交日期，保证同一提交跨天重编二进制一致；无 git 时回落当前日期。
set(_vfp_git_exe "git")
if(GIT_FOUND AND GIT_EXECUTABLE)
    set(_vfp_git_exe "${GIT_EXECUTABLE}")
endif()
if(DEFINED ENV{SOURCE_DATE_EPOCH} AND NOT "$ENV{SOURCE_DATE_EPOCH}" STREQUAL "")
    string(TIMESTAMP VFP_BUILD_DATE "%Y-%m-%d" UTC)
else()
    execute_process(
        COMMAND "${_vfp_git_exe}" -C "${CMAKE_CURRENT_SOURCE_DIR}" show -s --format=%cs HEAD
        OUTPUT_VARIABLE VFP_BUILD_DATE
        OUTPUT_STRIP_TRAILING_WHITESPACE
        ERROR_QUIET
        RESULT_VARIABLE _vfp_date_rc)
    if(NOT _vfp_date_rc EQUAL 0 OR NOT VFP_BUILD_DATE MATCHES "^[0-9][0-9][0-9][0-9]-[0-9][0-9]-[0-9][0-9]$")
        string(TIMESTAMP VFP_BUILD_DATE "%Y-%m-%d")
    endif()
endif()
configure_file("${CMAKE_CURRENT_SOURCE_DIR}/cmake/Version.h.in"
               "${CMAKE_CURRENT_BINARY_DIR}/generated/Version.h" @ONLY)

# 构建期刷新：每次构建都跑（ALL），内容不变则不重写文件（不碰时间戳，避免无谓重编）。
add_custom_target(vfp_version_header ALL
    COMMAND "${CMAKE_COMMAND}"
            "-DHEADER=${CMAKE_CURRENT_BINARY_DIR}/generated/Version.h"
            "-DTEMPLATE=${CMAKE_CURRENT_SOURCE_DIR}/cmake/Version.h.in"
            "-DREPO=${CMAKE_CURRENT_SOURCE_DIR}"
            "-DVERSION=${PROJECT_VERSION}"
            "-DGIT=${_vfp_git_exe}"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/RefreshVersionHeader.cmake"
    COMMENT "刷新 Version.h（本次构建的 git 短哈希）")

# 启用测试：必须在顶层调用，否则 add_test() 只定义目标而不注册用例，
# 生成的 build/ 目录下不会有 CTestTestfile.cmake，`ctest` 会报 "No tests were found"。
enable_testing()

# 导出 compile_commands.json 用于 clangd 和 MCP 工具
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

# C++17
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

# OP-080：确定性构建（可复现产物哈希）。
# /Brepro 去掉 PE 时间戳与增量链接噪声；/PDBALTPATH 让产物里只记 PDB 文件名。
# 注：/pathmap 需要 /experimental:deterministic（本机 MSVC 实测被忽略并告警 D9007），
# 产品产物在仅 /Brepro + /PDBALTPATH 下已逐字节一致，故不启用实验性开关。
if(MSVC)
    add_compile_options(/Brepro)
    add_link_options(/Brepro "/PDBALTPATH:%_PDB%")
endif()

# Qt 自动编译
set(CMAKE_AUTOUIC ON)
set(CMAKE_AUTOMOC ON)
set(CMAKE_AUTORCC ON)
set(CMAKE_AUTOUIC_SEARCH_PATHS ${CMAKE_CURRENT_SOURCE_DIR}/ui)

# 输出到 bin 目录，方便放 DLL
set(CMAKE_RUNTIME_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/bin)

# Qt6
find_package(Qt6 REQUIRED COMPONENTS Widgets Core Gui Sql SerialPort Network SerialBus Concurrent Test Charts)

# OpenCV（替换版环境下替代 HALCON 区域链路的节点族；可用 -DOpenCV_DIR=... 覆盖）
# 4.13.0 官方包为 vc16（VS2019）构建，与 VS2022 链接在微软 C++ ABI 兼容保证范围内；
# 其 OpenCVConfig.cmake 对 VS2022 的编译器检查可能仍拒绝，故直接手动指定库。
if(NOT OpenCV_DIR)
    set(OpenCV_DIR "${CMAKE_CURRENT_SOURCE_DIR}/thirdparty/opencv/build")
endif()
set(OpenCV_INCLUDE_DIRS "${OpenCV_DIR}/include")
# Debug/Release 必须配对：MSVC Debug 使用 /MDd，若链接 Release 版 OpenCV（/MD）
# 会造成 CRT 不一致，跨 DLL 传递 STL/堆对象时可能堆损坏。
set(OpenCV_LIBS "$<IF:$<CONFIG:Debug>,${OpenCV_DIR}/x64/vc16/lib/opencv_world4130d.lib,${OpenCV_DIR}/x64/vc16/lib/opencv_world4130.lib>")

# HALCON（可用 CMake -DHALCON_ROOT=... 或环境变量 HALCONROOT 覆盖）
if(NOT DEFINED HALCON_ROOT AND DEFINED ENV{HALCONROOT})
    set(HALCON_ROOT "$ENV{HALCONROOT}")
endif()
if(NOT HALCON_ROOT)
    set(HALCON_ROOT "D:/Program Files/MVTec/HALCON-24.11-Progress-Steady")
endif()
set(HALCON_INCLUDE_DIRS
    ${HALCON_ROOT}/include
    ${HALCON_ROOT}/include/halconcpp
)
set(HALCON_LIBRARIES
    ${HALCON_ROOT}/lib/x64-win64/halconcpp.lib
    ${HALCON_ROOT}/lib/x64-win64/halcon.lib
)

# MVS 海康（可用 CMake -DMVS_ROOT=... 或环境变量 MVSROOT 覆盖）
if(NOT MVS_ROOT AND DEFINED ENV{MVSROOT})
    set(MVS_ROOT "$ENV{MVSROOT}")
endif()
if(NOT MVS_ROOT)
    set(MVS_ROOT "D:/MVS")
endif()
if(NOT EXISTS "${MVS_ROOT}/Development/Includes/MvCameraControl.h")
    message(WARNING
        "未找到 MVS 相机 SDK：${MVS_ROOT}/Development/Includes/MvCameraControl.h\n"
        "  请用 -DMVS_ROOT=<路径> 或设置环境变量 MVSROOT 指向 MVS 安装目录。")
endif()
set(MVS_INCLUDE_DIRS ${MVS_ROOT}/Development/Includes)
set(MVS_LIBRARIES ${MVS_ROOT}/Development/Libraries/win64/MvCameraControl.lib)

# 源文件
set(SOURCES
    src/AppLog.cpp
    src/SingleInstanceLock.cpp
    src/FlowRuntimeStats.cpp
    src/UiEventProfiler.cpp
    src/StatisticsReport.cpp
    src/StatisticsReportDialog.cpp
    src/ConsecutiveNgMonitor.cpp
    src/OperatorBoard.cpp
    src/AppDatabase.cpp
    src/HalconEnvCheck.cpp
    src/HelpDialog.cpp
    src/OpencvUtil.cpp
    src/ImageFileIO.cpp
    src/SavedImageLedger.cpp
    src/InspectionSpill.cpp
    src/DbWriteQueue.cpp
    src/ImageSaveQueue.cpp
    src/PathSafety.cpp
    src/ComputeBackend.cpp
    src/FeatureSearchNode.cpp
    src/FeatureLibraryDialog.cpp
    src/ObjectCountingNode.cpp
    src/ProjectPackager.cpp
    src/BoxAnnotatorDialog.cpp
    src/TrainingRunner.cpp
    src/TrainingRunnerDialog.cpp
    src/TrainingWizardDialog.cpp
    src/FeatureIndex.cpp
    src/OpencvThresholdNode.cpp
    src/OpencvAdaptiveThresholdNode.cpp
    src/OpencvAngleNode.cpp
    src/OpencvCropNode.cpp
    src/OpencvImageArithNode.cpp
    src/OpencvRotateNode.cpp
    src/OpencvPixelStatsNode.cpp
    src/OpencvBlobNode.cpp
    src/OpencvMorphNode.cpp
    src/OpencvEdgeNode.cpp
    src/OpencvFitLineNode.cpp
    src/OpencvFitCircleNode.cpp
    src/OpencvTemplateMatchNode.cpp
    src/OpencvFeatureMatchNode.cpp
    src/OpencvDefectNode.cpp
    src/AnomalyBaseline.cpp
    src/AnomalyDetectNode.cpp
    src/OpencvCaliperNode.cpp
    src/OpencvTrainClassifierNode.cpp
    src/OpencvClassifyNode.cpp
    src/DnnInferNode.cpp
    src/DnnDetectNode.cpp
    src/DnnNetCache.cpp
src/ModelCache.cpp
    src/DnnSegmentNode.cpp
    src/CameraIoNode.cpp
    src/DeepOcrNode.cpp
    src/OpencvTrackNode.cpp
    src/OpencvCalibNode.cpp
    src/OpencvUndistortNode.cpp
    src/OpencvQrNode.cpp
    src/ZxingBarcodeNode.cpp
    src/TesseractOcrNode.cpp
    src/VisionWorkbenchStyle.cpp
    src/BrandHeader.cpp
    src/NodeFactory.cpp
    src/NodeRegistry.cpp
    src/MainWindow.cpp
    src/WelcomeDialog.cpp
    src/NodeBase.cpp
    src/HalconNode.cpp
    src/NodeSelfTest.cpp
    src/BlurNode.cpp
    src/TranslateImageNode.cpp
    src/ResizeNode.cpp
    src/MirrorNode.cpp
    src/HistogramEqualizeNode.cpp
    src/ContrastStretchNode.cpp
    src/SharpenNode.cpp
    src/GrayStretchNode.cpp
    src/MedianFilterNode.cpp
    src/ImageSubNode.cpp
    src/ImageDivNode.cpp
    src/ImageInvertNode.cpp
    src/ConvertImageNode.cpp
    src/ChannelSplitNode.cpp
    src/ChannelMergeNode.cpp
    src/CornerNode.cpp
    src/PointLineDistanceNode.cpp
    src/PointCircleDistanceNode.cpp
    src/DistanceMeasureNode.cpp
    src/LineLineMeasureNode.cpp   # 线线测量：交点/夹角/绝对距离（订阅或坐标绘制；纯几何）
    src/LineCircleMeasureNode.cpp # 线圆测量：交点/垂足/圆心到直线距离（纯几何）
    src/CircleCircleMeasureNode.cpp # 圆圆测量：交点/圆心距/位置关系（纯几何）
    src/PositionCorrectNode.cpp
    src/CoordinateTransformNode.cpp
    src/NPointCalibNode.cpp
    src/HandEyeCalibNode.cpp
    src/CalibrationManager.cpp
    src/DistanceNode.cpp
    src/ConditionalNode.cpp
    src/LoopNode.cpp
    src/DisplaySinkNode.cpp
    src/WriteFileNode.cpp
    src/OutputImageNode.cpp
    src/LargeFileImageStore.cpp
    src/LargeFileStoreDialog.cpp
    src/CommunicationNodeBase.cpp
    src/SerialCommNode.cpp
    src/UdpCommNode.cpp
    src/CommEventEditDialogs.cpp
    src/CommDeviceConfigDialog.cpp
    src/TcpCommNode.cpp
    src/ModbusNode.cpp
    src/FinsFrame.cpp
    src/FinsCommNode.cpp
    src/FinsConfigDialog.cpp
    src/ModbusConfigDialog.cpp
    src/PlcCommNode.cpp
    src/PlcConfigDialog.cpp
    src/MvsImageSourceNode.cpp
    src/CameraTaskLedger.cpp
    src/ColorConversionNode.cpp
    src/DataObject.cpp
    src/FlowScene.cpp
    src/FlowCanvasView.cpp
    src/FlowSceneAliveBlock.cpp
    src/NodeTemplateStore.cpp
    src/FlowExecutor.cpp
    src/CommunicationRoundOutputPort.cpp
    src/FlowCachePurgeLedger.cpp
    src/ExecutionControlPolicy.cpp
    src/OpenCvThreadPolicy.cpp
    src/StartupSettings.cpp
    src/WindowGeometryPolicy.cpp
    src/DatabaseSettings.cpp
    src/SchemeSwitchTable.cpp
    src/HalconWindow.cpp
    src/OverlayRenderer.cpp
    src/NodeOverlayCollector.cpp
    src/DisplayImageConverter.cpp
    src/DisplayFrameMailbox.cpp
    src/Connection.cpp
    src/ConnectionGraphicsItem.cpp
       src/NodeGraphicsItem.cpp
    src/Port.cpp
    src/PortGraphicsItem.cpp
    src/PortDataType.cpp
    src/PortConnectivity.cpp
    src/ProjectManager.cpp
    src/ProjectPaths.cpp
    src/AuxPanelManager.cpp
    src/ImageDisplayController.cpp
    src/ExecutionStatusController.cpp
    src/RecentFilesMenu.cpp
    src/AuxDialogMenuRouter.cpp
    src/ModuleEditorRegistry.cpp
    src/UITranslator.cpp
    src/ManualPathResolver.cpp
    src/RoundVariableFeed.cpp
    src/NodeIconPalette.cpp
    src/CalibrationBoard.cpp   # 工具菜单「标定板生成」：棋盘格/圆点板渲染与保存（纯数据面）
    src/DiagnosticsCollector.cpp   # 工具菜单「异常信息收集」：诊断报告生成与导出（纯数据面）
    src/FitRobust.cpp   # 直线稳健拟合（权重函数/剔除点/角度约束；纯数据面）
src/FitPointSource.cpp   # 拟合点集订阅：XLD/Region/Point/卡尺点集 → 分组点集（订阅优先，不回退图像）
src/CalibrationWizard.cpp   # 工具菜单「标定配置引导」：静态/动态/映射三类引导规格（纯数据面）
src/CalibrationWizardDialog.cpp   # 工具菜单「标定配置引导」：类型选择 + 官方步骤引导页
src/DeepOcrClient.cpp     # ADR-20261223：按需加载 DeepOCR 插件（纯 JSON 边界，无 HALCON 依赖）
    src/DeepOcrSelfTest.cpp   # --selftest-deepocr：换机后验证 DeepOCR 插件/模型/识别结果
    src/UpstreamWalk.cpp
    src/RoiGeometry.cpp
    src/FixtureValidation.cpp
    src/FlowRunContext.cpp
    src/FlowExecutorToken.cpp
    src/GlobalVariableManager.cpp
    src/GlobalVariableDialog.cpp
    src/GlobalCameraManager.cpp
    src/GlobalCameraDialog.cpp
    # Phase 4: Advanced features
    src/UserLoginDialog.cpp
    src/UserManagementDialog.cpp
    src/RecipeManager.cpp
    src/RecipeDialog.cpp
    src/AlarmHistoryDialog.cpp
    src/InspectionResultDialog.cpp
    src/ScriptNode.cpp
    src/ScriptSecurityPolicy.cpp
    # \u901A\u4FE1\u7B97\u5B50
    src/ReceiveDataNode.cpp
    src/SendDataNode.cpp
    # \u901A\u4FE1\u9644\u5C5E\u5DE5\u5177
    src/ProtocolParseNode.cpp
    src/FormatNode.cpp
    # 逻辑与数据：Phase5
    src/FormulaNode.cpp
    src/DelayNode.cpp
    src/SubFlowNode.cpp
    src/CounterNode.cpp
    src/FilterNode.cpp
    src/ClassifyNode.cpp
    src/SortNode.cpp
    src/RecordNode.cpp
    # Communication architecture refactor
    src/CommunicationManager.cpp
    src/UiLogBus.cpp
    src/CommunicationManagerDialog.cpp
    src/VmDeviceCreateDialog.cpp
    src/CommMonitorDialog.cpp
    src/CommMonitorPane.cpp
    src/ReceiveEvent.cpp
    src/SendEvent.cpp
    src/HeartbeatManager.cpp
    src/GlobalTriggerManager.cpp
    src/GlobalTriggerDialog.cpp
    src/CommResponseManager.cpp
    src/RegisterSpaceBar.cpp
    # Phase 6: 系统级
    src/SessionManager.cpp
    src/FactoryPasswordGuard.cpp
    src/OperationLogDialog.cpp
    src/ParameterSearchDialog.cpp
    src/CodeExportDialog.cpp
    src/ReportDialog.cpp
    # Phase 7: 深度学习
    # 自定义运行界面（对齐 VM4.4）
    src/RuntimeInterface.cpp
    src/RuntimeInterfaceView.cpp
    src/RuntimeInterfaceDesigner.cpp
    # VisionMaster 对标优化组件
    src/PerformancePanel.cpp
    src/OutputDataViewer.cpp
    src/ResultTablePanel.cpp
    src/VariablePanel.cpp
    src/PanelVisibilityStore.cpp
    src/RecoveryStore.cpp
    src/ReportAutoExport.cpp
    src/NodeGroupItem.cpp
    src/FlowSnippet.cpp
    src/YieldMonitor.cpp
    src/NodeSearchWidget.cpp
    src/ConnectionDragHelper.cpp
    src/HelpViewer.cpp
    src/ModuleEditorDialog.cpp
    src/TemplateConfigDialog.cpp
    src/CommentGraphicsItem.cpp
    src/FlowVariableDialog.cpp
    src/AnnotationDialog.cpp
    # 方案加密 / 只读导出（G-P1-10）
    src/SchemeCrypto.cpp
    src/SchemePackage.cpp
    # 国际化（G-P1-5）
    src/I18n.cpp
)

set(HEADERS
    include/AppLog.h
    include/DisplayImageConverter.h
    include/DisplayFrameMailbox.h
    include/NodeResultFields.h   # U-18：判红原因字段的唯一口径（发布侧/作废侧共用谓词）
    include/VmSharedText.h        # VM 对标批次共享 UI 文案（G-4 重复中文句闸）
    include/ProjectLoadNotes.h   # U-34：载入留痕接可见面的唯一接线
    include/FlowRuntimeStats.h
    include/UiEventProfiler.h
    include/FlowCanvasStyle.h
    include/OpenCvThreadPolicy.h
    include/StartupSettings.h
    include/WindowGeometryPolicy.h
    include/DatabaseSettings.h
    include/SchemeSwitchTable.h
    include/StatisticsReport.h
    include/StatisticsReportDialog.h
    include/AppDatabase.h
    include/InspectionRecord.h
    include/HalconEnvCheck.h
    include/HelpDialog.h
    include/OpencvUtil.h
    include/ImageFileIO.h
    include/SavedImageLedger.h
    include/InspectionSpill.h
    include/DbWriteQueue.h
    include/ImageSaveQueue.h
    include/OpencvThresholdNode.h
    include/OpencvAdaptiveThresholdNode.h
    include/OpencvAngleNode.h
    include/OpencvCropNode.h
    include/OpencvImageArithNode.h
    include/OpencvRotateNode.h
    include/OpencvPixelStatsNode.h
    include/OpencvBlobNode.h
    include/OpencvMorphNode.h
    include/OpencvEdgeNode.h
    include/OpencvFitLineNode.h
    include/OpencvFitCircleNode.h
    include/FitRobust.h
    include/FitPointSource.h
    include/OpencvTemplateMatchNode.h
    include/OpencvFeatureMatchNode.h
    include/OpencvDefectNode.h
    include/AnomalyBaseline.h
    include/AnomalyDetectNode.h
    include/OpencvCaliperNode.h
    include/ClassifierTrainer.h
    include/OpencvTrainClassifierNode.h
    include/OpencvClassifyNode.h
    include/DeepOcrClient.h
    include/DeepOcrNode.h
    include/OpenCvTracker.h
    include/OpencvTrackNode.h
    include/DnnInferNode.h
    include/DnnDetectNode.h
    include/DnnSegmentNode.h
    include/CameraIoNode.h
    include/OpencvCalibNode.h
    include/OpencvUndistortNode.h
    include/OpencvQrNode.h
    include/ZxingBarcodeNode.h
    include/TesseractOcrNode.h
    include/VisionWorkbenchStyle.h
    include/BrandHeader.h
    include/VisionIntegrationPolicy.h
    include/ParamSpec.h
    include/NodeDescriptor.h
    include/NodeFactory.h
    include/NodeRegistry.h
    include/MainWindow.h
    include/WelcomeDialog.h
    include/NodeBase.h
    include/HalconNode.h
    include/NodeSelfTest.h
    include/BlurNode.h
    include/TranslateImageNode.h
    include/ResizeNode.h
    include/MirrorNode.h
    include/HistogramEqualizeNode.h
    include/ContrastStretchNode.h
    include/SharpenNode.h
    include/GrayStretchNode.h
    include/MedianFilterNode.h
    include/ImageSubNode.h
    include/ImageDivNode.h
    include/ImageInvertNode.h
    include/ConvertImageNode.h
    include/ChannelSplitNode.h
    include/ChannelMergeNode.h
    include/CornerNode.h
    include/PointLineDistanceNode.h
    include/LineLineMeasureNode.h
    include/LineCircleMeasureNode.h
    include/CircleCircleMeasureNode.h
    include/PointCircleDistanceNode.h
    include/DistanceMeasureNode.h
    include/PositionCorrectNode.h
    include/CoordinateTransformNode.h
    include/NPointCalibNode.h
    include/HandEyeCalibNode.h
    include/CalibrationManager.h
    include/DistanceNode.h
    include/ConditionalNode.h
    include/LoopNode.h
    include/DisplaySinkNode.h
    include/WriteFileNode.h
    include/OutputImageNode.h
    include/CommunicationNodeBase.h
    include/SerialCommNode.h
    include/UdpCommNode.h
    include/CommEventEditDialogs.h
    include/CommDeviceConfigDialog.h
    include/VmDeviceCreateDialog.h
    include/VmWidgets.h
    include/TcpCommNode.h
    include/ModbusNode.h
    include/FinsFrame.h
    include/FinsCommNode.h
    include/FinsConfigDialog.h
    include/ModbusConfigDialog.h
    include/PlcCommNode.h
    include/PlcConfigDialog.h
    include/registerbyteorder.h
    # Phase 4: Advanced features
    include/UserLoginDialog.h
    include/UserManagementDialog.h
    include/RecipeManager.h
    include/RecipeDialog.h
    include/AlarmHistoryDialog.h
    include/InspectionResultDialog.h
    include/LargeFileImageStore.h
    include/LargeFileStoreDialog.h
    include/ScriptNode.h
    include/ScriptSecurityPolicy.h
    # \u901A\u4FE1\u7B97\u5B50
    include/ReceiveDataNode.h
    include/SendDataNode.h
    # \u901A\u4FE1\u9644\u5C5E\u5DE5\u5177
    include/ProtocolParseNode.h
    include/FormatNode.h
    # 逻辑与数据：Phase5
    include/FormulaNode.h
    include/DelayNode.h
    include/SubFlowNode.h
    include/SubFlowDefs.h
    include/CounterNode.h
    include/FilterNode.h
    include/ClassifyNode.h
    include/SortNode.h
    include/RecordNode.h
    include/MvsImageSourceNode.h
    include/CameraTaskLedger.h
    include/ColorConversionNode.h
    include/ImageFrame.h
    include/DataObject.h
    include/FlowScene.h
    include/FlowCanvasView.h
    include/FlowSceneAliveBlock.h
    include/NodeTemplateStore.h
    include/FlowExecutor.h
    include/HalconWindow.h
    include/OverlayRenderer.h
    include/NodeOverlayCollector.h
    include/Connection.h
    include/ConnectionGraphicsItem.h
       include/NodeGraphicsItem.h
    include/Port.h
    include/PortGraphicsItem.h
    include/PortDataType.h
    include/PortConnectivity.h
    include/ProjectManager.h
    include/AuxPanelManager.h
    include/ImageDisplayController.h
    include/ExecutionStatusController.h
    include/RecentFilesMenu.h
    include/RecoveryStore.h
    include/ReportAutoExport.h
    include/NodeGroupItem.h
    include/FlowSnippet.h
    include/YieldMonitor.h
    include/ConsecutiveNgMonitor.h
    include/OperatorBoard.h
    include/GlobalVariableManager.h
    include/GlobalVariableDialog.h
    include/GlobalCameraManager.h
    include/GlobalCameraDialog.h
    # Communication architecture refactor
    include/CommunicationManager.h
    include/CommunicationManagerDialog.h
    include/CommMonitorDialog.h
    include/CommMonitorPane.h
    include/UiLogBus.h
    include/ReceiveEvent.h
    include/SendEvent.h
    include/BytePackLayout.h
    include/GraphDocument.h
    include/ExecutionPlan.h
    include/PlanNodeFactory.h
    include/RoundResult.h
    include/RoundCapturePort.h
    include/ProductionFrameQueue.h
    include/ProductionCaptureAdapter.h
    include/ProductionCapturePort.h
    include/CameraOwnerContract.h
    include/RoundResultOutput.h
    include/CommunicationRoundOutputPort.h
    include/RoundSummaryRecord.h
    include/NodeFailureRecord.h
    include/HeartbeatManager.h
    include/GlobalTriggerManager.h
    include/GlobalTriggerDialog.h
    include/CommResponseManager.h
    include/RegisterSpaceBar.h
    # Phase 6: 系统级
    include/SessionManager.h
    include/OperationLogDialog.h
    include/ParameterSearchDialog.h
    include/CodeExportDialog.h
    include/ReportDialog.h
    # Phase 7: 深度学习
    # 自定义运行界面（对齐 VM4.4）
    include/RuntimeInterface.h
    include/RuntimeInterfaceView.h
    include/RuntimeInterfaceDesigner.h
    # VisionMaster 对标优化组件
    include/PerformancePanel.h
    include/OutputDataViewer.h
    include/NodeSearchWidget.h
    include/ConnectionDragHelper.h
    include/HelpViewer.h
    include/ResultTablePanel.h
    include/CalibrationWizard.h
    include/CalibrationWizardDialog.h
    include/DeepOcrSelfTest.h
    include/FocusGuard.h
    include/VariablePanel.h
    include/ModuleEditorDialog.h
    include/TemplateConfigDialog.h
    include/CommentGraphicsItem.h
    include/FlowVariableDialog.h
    include/AnnotationDialog.h
    # 方案加密 / 只读导出（G-P1-10）
    include/SchemeCrypto.h
    include/SchemePackage.h
    include/I18n.h
)

set(UI_FILES
    ui/MainWindow.ui
)

# ZXing-C++（条码解码，Apache 2.0；thirdparty/zxing 由源码编译安装）
if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/thirdparty/zxing/lib/cmake/ZXing/ZXingConfig.cmake")
    set(ZXing_DIR "${CMAKE_CURRENT_SOURCE_DIR}/thirdparty/zxing/lib/cmake/ZXing")
    find_package(ZXing REQUIRED)
endif()

# Tesseract OCR（Apache 2.0；thirdparty/tesseract 由源码编译安装）
if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/thirdparty/tesseract/lib/cmake/tesseract/TesseractConfig.cmake")
    set(Leptonica_DIR "${CMAKE_CURRENT_SOURCE_DIR}/thirdparty/leptonica/lib/cmake/leptonica")
    set(tesseract_DIR "${CMAKE_CURRENT_SOURCE_DIR}/thirdparty/tesseract/lib/cmake/tesseract")
    find_package(tesseract REQUIRED)
endif()

# ---------------------------------------------------------------
# OP-013 首个独立 domain/interface 目标
# ---------------------------------------------------------------
# vfp_domain 不编译 QObject/Widget/QGraphics 实现，只暴露纯 QtCore 值类型契约。
# 旧 vfp_core 继续复用这些头；新测试不链 vfp_core，确保依赖方向可独立验证。
add_library(vfp_domain STATIC
    src/FlowRunContext.cpp
)
target_include_directories(vfp_domain PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/include
)
target_link_libraries(vfp_domain PUBLIC Qt6::Core)

# OP-021 代表算子的纯执行层：只依赖 QtCore + OpenCV，不依赖 vfp_core/GUI/HALCON
add_library(vfp_operators STATIC
    src/PureOperators.cpp
)
target_include_directories(vfp_operators PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/include
    ${OpenCV_INCLUDE_DIRS}
)
target_link_libraries(vfp_operators PUBLIC Qt6::Core Qt6::Gui ${OpenCV_LIBS})

# ---------------------------------------------------------------
# 核心对象库
# ---------------------------------------------------------------
# 除 main.cpp 外的全部源码放入 OBJECT 库，只编译一次，主程序与各测试目标
# 通过 target_link_libraries(... vfp_core) 直接复用其目标文件与使用要求。
#
# 之所以必须这样做：节点基类 HalconNode 的参数面板会访问 FlowScene /
# GlobalVariableManager，而 FlowScene 又依赖 NodeFactory → NodeRegistry →
# 全部 ~64 个算子。任何测试只要链接到节点实现，就必然需要整个工程的目标文件。
# 原先各测试目标只列出少量 .cpp，链接期必然失败；同时还会重复编译上百个文件。
add_library(vfp_core OBJECT
    ${SOURCES}
    ${HEADERS}
    ${UI_FILES}
)

# AUTOMOC 对新增 Q_OBJECT 头偶发不扫（2026-10-27 实测）：把头显式列进目标源，
# 强制生成 moc_FeatureSearchNode.cpp。
target_sources(vfp_core PRIVATE include/FeatureSearchNode.h include/FeatureLibraryDialog.h include/TrainingWizardDialog.h include/ObjectCountingNode.h include/BoxAnnotatorDialog.h include/TrainingRunnerDialog.h include/TrainingRunner.h include/CommMonitorPane.h)
# 构建顺序：Version.h 必须在该库编译任何源文件之前刷新（P1-3）
add_dependencies(vfp_core vfp_version_header)

# 嵌入手册（软件内 F1 查看的兜底资源；外部 docs/ 文件优先覆盖）
# 放在 OBJECT 库上：生成的目标文件会被所有使用方包含，资源注册不会丢失
qt_add_resources(vfp_core manual_resources
    PREFIX "/"
    FILES "docs/用户操作手册.md"
)

# PUBLIC：使用方（主程序/测试）自动继承头文件路径与链接库
target_include_directories(vfp_core PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/include
    "${CMAKE_CURRENT_BINARY_DIR}/generated"   # Version.h（configure_file 生成）
    ${MVS_INCLUDE_DIRS}
    ${OpenCV_INCLUDE_DIRS}
    "${CMAKE_CURRENT_SOURCE_DIR}/thirdparty/zxing/include"
    "${CMAKE_CURRENT_SOURCE_DIR}/thirdparty/tesseract/include"
    "${CMAKE_CURRENT_SOURCE_DIR}/thirdparty/leptonica/include"
)

target_link_libraries(vfp_core PUBLIC
    Qt6::Widgets
    Qt6::Core
    Qt6::Gui
    Qt6::Charts
    Qt6::Sql
    Qt6::SerialPort
    Qt6::Network
    Qt6::SerialBus
    Qt6::Concurrent
    ${MVS_LIBRARIES}
    ${OpenCV_LIBS}
    vfp_operators
    dbghelp.lib
    psapi.lib
)
if(TARGET ZXing::ZXing)
    target_link_libraries(vfp_core PUBLIC ZXing::ZXing)
endif()
if(TARGET Tesseract::libtesseract)
    target_link_libraries(vfp_core PUBLIC Tesseract::libtesseract)
endif()

# Windows CNG（迁移态，与 SchemeCrypto 头注同源）：AES 单块原语与 PBKDF2 派生走 BCrypt
if(WIN32)
    target_link_libraries(vfp_core PUBLIC bcrypt)
    # WS-04：启动关闭设置的方案密码用 DPAPI（CryptProtectData/CryptUnprotectData）保护
    target_link_libraries(vfp_core PUBLIC crypt32)
endif()

# Windows 平台：彻底解决 UTF-8 警告与 PDB 并发写冲突
if(WIN32 AND MSVC)
    target_compile_options(vfp_core PUBLIC
        /utf-8           # 保证项目中文不乱码（使用方同样需要）
    )
    target_compile_options(vfp_core PRIVATE
        /wd4828          # 直接屏蔽 MVS 头文件编码警告（最有效）
        /FS              # 强制同步 PDB 写入，解决 C1041 多进程 PDB 锁冲突
    )
endif()

# ---------------------------------------------------------------
# 主程序：仅 main.cpp + 核心对象库
# ---------------------------------------------------------------
add_executable(VisionFlowPlatform src/main.cpp)
target_link_libraries(VisionFlowPlatform PRIVATE vfp_core)

if(WIN32)
    set_target_properties(VisionFlowPlatform PROPERTIES
        WIN32_EXECUTABLE ON
    )
endif()

# ---------------------------------------------------------------
# ADR-20261223：DeepOCR 可选插件（唯一允许链接 HALCON 的产品目标）。
# 非 OCR 核心/主程序/测试完全不 include/link/load HALCON；核心仅在执行
# DeepOCR 或自检时通过 DeepOcrClient 按需加载本 DLL。
# 依赖文件缺失时跳过插件构建（核心仍可零 HALCON 构建并通过全部非 OCR 测试）。
# ---------------------------------------------------------------
set(VFP_DEEPOCR_PLUGIN_LIBS "${HALCON_ROOT}/lib/x64-win64/halconcpp.lib")
set(VFP_DEEPOCR_PLUGIN_LIBS "${VFP_DEEPOCR_PLUGIN_LIBS}" "${HALCON_ROOT}/lib/x64-win64/halcon.lib")
if(EXISTS "${HALCON_ROOT}/lib/x64-win64/halconcpp.lib"
   AND EXISTS "${HALCON_ROOT}/lib/x64-win64/halcon.lib"
   AND EXISTS "${HALCON_ROOT}/include/halconcpp/HalconCpp.h")
    add_library(vfp_deepocr_halcon SHARED src/DeepOcrHalconPlugin.cpp)
    target_include_directories(vfp_deepocr_halcon PRIVATE
        ${HALCON_INCLUDE_DIRS}
        ${OpenCV_INCLUDE_DIRS})
    target_link_libraries(vfp_deepocr_halcon PRIVATE
        Qt6::Core
        ${OpenCV_LIBS}
        ${VFP_DEEPOCR_PLUGIN_LIBS})
    if(MSVC)
        target_compile_options(vfp_deepocr_halcon PRIVATE /utf-8)
    endif()
    # 构建目录与主程序同目录，开发期直接可被 QLibrary 找到；同步部署到 dist 供现场运行。
    add_custom_command(TARGET vfp_deepocr_halcon POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E make_directory
                "${CMAKE_CURRENT_SOURCE_DIR}/dist/VisionFlowPlatform"
        COMMAND ${CMAKE_COMMAND} -E copy_if_different
                "$<TARGET_FILE:vfp_deepocr_halcon>"
                "${CMAKE_CURRENT_SOURCE_DIR}/dist/VisionFlowPlatform/")
    add_dependencies(VisionFlowPlatform vfp_deepocr_halcon)
    message(STATUS "DeepOCR 插件已启用（仅插件目标链接 HALCON）")
else()
    message(STATUS "未找到 HALCON 开发库，跳过 DeepOCR 可选插件构建（核心照常零 HALCON 构建）")
endif()

# ---------------------------------------------------------------
# 国际化（G-P1-5）：把仓库内的 .ts 编译为 .qm 并部署到运行/分发目录。
# 更新翻译源：源码改动后执行 `lupdate src ui -ts translations/visionflow_en.ts`，
# 再用 translations/apply_en_translations.py 填入英文，最后重跑本段生成 .qm。
# 直接用 lrelease 可执行文件（避免依赖可能未随 Qt6 主包发布的 LinguistTools CMake 组件）。
# ---------------------------------------------------------------
set(VFP_TS_DIR "${CMAKE_CURRENT_SOURCE_DIR}/translations")
set(VFP_TS "${VFP_TS_DIR}/visionflow_en.ts")
set(VFP_QM "${VFP_TS_DIR}/visionflow_en.qm")
# 从 Qt6Core 的安装前缀推导 bin 目录（<prefix>/lib/cmake/Qt6Core -> <prefix>/bin）
get_filename_component(_VFP_QT_PREFIX "${Qt6Core_DIR}/../../.." ABSOLUTE)
find_program(VFP_LRELEASE_EXECUTABLE
    NAMES lrelease lrelease-qt6
    HINTS "${_VFP_QT_PREFIX}/bin" "${Qt6_DIR}/../../../bin")
if(VFP_LRELEASE_EXECUTABLE AND EXISTS "${VFP_TS}")
    add_custom_command(
        OUTPUT "${VFP_QM}"
        COMMAND "${VFP_LRELEASE_EXECUTABLE}" "${VFP_TS}" -qm "${VFP_QM}"
        DEPENDS "${VFP_TS}"
        COMMENT "编译英文翻译 visionflow_en.qm")
    add_custom_target(vfp_translations DEPENDS "${VFP_QM}")
    add_dependencies(VisionFlowPlatform vfp_translations)

    # 部署到构建输出目录（build/bin/<config>/translations），供本地运行与测试加载
    add_custom_command(TARGET VisionFlowPlatform POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E make_directory
                "$<TARGET_FILE_DIR:VisionFlowPlatform>/translations"
        COMMAND ${CMAKE_COMMAND} -E copy_if_different "${VFP_QM}"
                "$<TARGET_FILE_DIR:VisionFlowPlatform>/translations/")
    # 同步部署到分发目录（dist/VisionFlowPlatform/translations），供现场运行加载
    add_custom_command(TARGET VisionFlowPlatform POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E make_directory
                "${CMAKE_CURRENT_SOURCE_DIR}/dist/VisionFlowPlatform/translations"
        COMMAND ${CMAKE_COMMAND} -E copy_if_different "${VFP_QM}"
                "${CMAKE_CURRENT_SOURCE_DIR}/dist/VisionFlowPlatform/translations/")
else()
    # AB2：原来整段静默跳过——构建机没装 lrelease 时照样出包，英文现场拿到中文界面
    # 而 CI/部署/发布三道闸全绿。源翻译存在就必须能生成 .qm，否则配置阶段直接失败。
    message(FATAL_ERROR "缺少英文翻译构建条件：需要 translations/visionflow_en.ts 与 lrelease"
                        "（Qt bin 目录），否则无法生成 visionflow_en.qm，禁止静默出包")
endif()

# ADR-20261223：旧 HALCON 冒烟/探针目标已退役，不再构建也不链接 HALCON。
# 仅 DeepOCR 插件目标允许链接 HALCON（见下方 vfp_deepocr_halcon）。


if(MSVC)
    add_executable(tracker_test tests/tracker_test.cpp)
    target_include_directories(tracker_test PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/include ${OpenCV_INCLUDE_DIRS})
    target_link_libraries(tracker_test PRIVATE ${OpenCV_LIBS})
    target_compile_options(tracker_test PRIVATE /utf-8)
endif()

# QtTest 用例统一经 tools/run_qtest.cmake 转发结果（W-A）：QtTest 的 plain-text 日志通道在
# stdout 被重定向时（ctest 的管道即是）一条都不写，故直接 add_test(COMMAND exe) 收不到任何
# PASS/FAIL 明细，门禁变红却无从定位。包装用 cmake.exe 的 stdout 把结果文件内容打给 ctest，
# 并加"无 Totals / 有 failed / 0 passed 即判红"三道闸。根因与实测对照见该文件头。
function(vfp_add_qtest)
    cmake_parse_arguments(QTEST "" "NAME;TARGET" "ARGS" ${ARGN})
    if(NOT QTEST_NAME OR NOT QTEST_TARGET)
        message(FATAL_ERROR "vfp_add_qtest 需要 NAME 与 TARGET")
    endif()
    # ARGS 作为分号列表整体传给 -DVFP_ARGS，由 run_qtest.cmake 按列表展开。实测两种写法
    # （单个 -DVFP_ARGS=a;b;c 与逐条 -DVFP_ARGn）都能完整到达子进程，含空格的单个 argv
    # 也保得住；真正会出错的是脚本里按空格 separate_arguments，那会把 "a b" 拆成两个。
    add_test(NAME ${QTEST_NAME}
        COMMAND ${CMAKE_COMMAND}
                "-DVFP_EXE=$<TARGET_FILE:${QTEST_TARGET}>"
                "-DVFP_LOG=${CMAKE_CURRENT_BINARY_DIR}/Testing/${QTEST_NAME}.txt"
                "-DVFP_ARGS=${QTEST_ARGS}"
                -P "${CMAKE_CURRENT_SOURCE_DIR}/tools/run_qtest.cmake")
endfunction()

# 节点核心功能单元测试（参数管理、序列化、端口、公式求值）
# 链接 vfp_core 即可获得全部算子实现、AUTOMOC 生成物与依赖库
if(MSVC)
    add_executable(node_core_test tests/node_core_test.cpp)
    target_link_libraries(node_core_test PRIVATE vfp_core Qt6::Test)
    vfp_add_qtest(NAME NodeCoreTest TARGET node_core_test)
endif()

# B1 统一输出端口门槛线：注册表里每个工具只有一个输出点（第 2..N 个折叠成具名子结果）
if(MSVC)
    add_executable(single_output_port_test tests/single_output_port_test.cpp)
    # Widgets：老方案端口迁移那条腿要真的 FlowScene/QGraphicsScene（QTEST_MAIN 建 QApplication）
    target_link_libraries(single_output_port_test PRIVATE vfp_core Qt6::Test Qt6::Widgets)
    vfp_add_qtest(NAME SingleOutputPortTest TARGET single_output_port_test)
    # 本用例遍历整个注册表 ⇒ 静态库会拉进 MVS 相机源节点，启动就需要 MvCameraControl.dll。
    # 与 GUI 用例同一套注入（dist/VisionFlowPlatform 进 PATH），否则干净环境直接 0xc0000135。
    set_tests_properties(SingleOutputPortTest PROPERTIES
        ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:${CMAKE_CURRENT_SOURCE_DIR}/dist/VisionFlowPlatform")
endif()

# OpenCV 节点序列化测试（toJson/fromJson 完整性验证）
if(MSVC)
    add_executable(opencv_serialization_test tests/opencv_serialization_test.cpp)
    target_link_libraries(opencv_serialization_test PRIVATE vfp_core Qt6::Test)
    vfp_add_qtest(NAME OpencvSerializationTest TARGET opencv_serialization_test)
endif()

# OpenCV 角度/面积测量功能测试（🥇：角度几何计算 + Blob 面积端口）
if(MSVC)
    add_executable(opencv_angle_area_test tests/opencv_angle_area_test.cpp)
    target_link_libraries(opencv_angle_area_test PRIVATE vfp_core Qt6::Test)
    vfp_add_qtest(NAME OpencvAngleAreaTest TARGET opencv_angle_area_test)
endif()

# 采集策略·大文件存图（VM 4.4 手册 11.5）：批量写盘 / 读取 / 解包
if(MSVC)
    add_executable(large_file_store_test tests/large_file_store_test.cpp)
    target_link_libraries(large_file_store_test PRIVATE vfp_core Qt6::Test)
    vfp_add_qtest(NAME LargeFileStoreTest TARGET large_file_store_test)
    # 与 GUI 用例同一套注入（dist/VisionFlowPlatform 进 PATH），否则干净环境启动即 0xc0000135
    set_tests_properties(LargeFileStoreTest PROPERTIES
        ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:${CMAKE_CURRENT_SOURCE_DIR}/dist/VisionFlowPlatform")
endif()

# ONNX 目标检测功能测试（🥈：YOLO 输出解析/NMS/坐标映射 + 序列化 + 缺模型降级）
if(MSVC)
    add_executable(dnn_detect_test tests/dnn_detect_test.cpp)
    target_link_libraries(dnn_detect_test PRIVATE vfp_core Qt6::Test)
    vfp_add_qtest(NAME DnnDetectTest TARGET dnn_detect_test)
endif()

# ONNX 分割功能测试（🥇 G-P0-2：语义/实例输出解析 + 掩膜几何 + 连通域 + 降级 + 端到端）
if(MSVC)
    add_executable(dnn_segment_test tests/dnn_segment_test.cpp)
    target_link_libraries(dnn_segment_test PRIVATE vfp_core Qt6::Test)
    # 端到端用例用 tests/gen_min_seg_onnx.py 现生成最小模型（需要 python+onnx；
    # 不可用时该用例自动 QSKIP，不把它变成环境相关的红灯）
    file(TO_CMAKE_PATH "${CMAKE_CURRENT_SOURCE_DIR}" VFP_TEST_SRC_DIR)
    target_compile_definitions(dnn_segment_test PRIVATE
        VFP_TEST_SOURCE_DIR="${VFP_TEST_SRC_DIR}")
    vfp_add_qtest(NAME DnnSegmentTest TARGET dnn_segment_test)
endif()

# OpenCV 缺陷检测（标准件/黄金模板比对）功能测试（P1-1：基础差影 + 对齐归一化 + 边缘抑制）
if(MSVC)
    add_executable(opencv_defect_align_test tests/opencv_defect_align_test.cpp)
    target_link_libraries(opencv_defect_align_test PRIVATE vfp_core Qt6::Test)
    vfp_add_qtest(NAME OpencvDefectAlignTest TARGET opencv_defect_align_test)
endif()

# 特征匹配（阶段 C 的 C1）：合成图上的旋转/尺度定位（角度/尺度/中心有真值）+ 三条失败面
# + FLANN 不适用时的改路留痕 + 冒烟合成件"无特征可教学"归类；序列化用例在 OpencvSerializationTest
if(MSVC)
    add_executable(feature_match_test tests/feature_match_test.cpp)
    target_link_libraries(feature_match_test PRIVATE vfp_core Qt6::Test)
    vfp_add_qtest(NAME FeatureMatchTest TARGET feature_match_test)
endif()

# 标定链路（阶段 C 的 C2）：已知内参 K 投影的合成帧驱动 OpencvCalibNode（①②）+ N 点/手眼矩阵对真值
# （④⑤）+ CalibrationManager 与坐标换算消费端（⑥）+ 失败路径判红回归锁（⑦，§3.2 结论 D）
if(MSVC)
    add_executable(calib_chain_test tests/calib_chain_test.cpp)
    target_link_libraries(calib_chain_test PRIVATE vfp_core Qt6::Test)
    vfp_add_qtest(NAME CalibChainTest TARGET calib_chain_test)
endif()

# 计量精度离线基线：卡尺亚像素链路的偏差/重复性/线性/倾斜剖面/边对宽度（合成真值，非真机）
if(MSVC)
    add_executable(measurement_metrology_test tests/measurement_metrology_test.cpp)
    target_link_libraries(measurement_metrology_test PRIVATE vfp_core Qt6::Test)
    vfp_add_qtest(NAME MeasurementMetrologyTest TARGET measurement_metrology_test)
    # 与其它 vfp_core 用例同一套注入：整库链接会把 MVS 相机源拉进来，启动需要 MvCameraControl.dll
    set_tests_properties(MeasurementMetrologyTest PROPERTIES
        ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:${CMAKE_CURRENT_SOURCE_DIR}/dist/VisionFlowPlatform")
endif()

# 异常检测（G-P1-2 后端 A：OK 样本逐像素统计基线）功能测试
if(MSVC)
    add_executable(anomaly_detect_test tests/anomaly_detect_test.cpp)
    target_link_libraries(anomaly_detect_test PRIVATE vfp_core Qt6::Test)
    vfp_add_qtest(NAME AnomalyDetectTest TARGET anomaly_detect_test)
endif()

# 全节点 execute() 冒烟门禁（P0-1 回归锁）：遍历注册表，默认参数 + 合成图必须成功
if(MSVC)
    add_executable(node_execute_smoke_test tests/node_execute_smoke_test.cpp)
    target_link_libraries(node_execute_smoke_test PRIVATE vfp_core Qt6::Test)
    vfp_add_qtest(NAME NodeExecuteSmokeTest TARGET node_execute_smoke_test)
endif()

# 统计报表（P1-11）纯计算与导出测试
if(MSVC)
    add_executable(statistics_report_test tests/statistics_report_test.cpp)
    target_link_libraries(statistics_report_test PRIVATE vfp_core Qt6::Test)
    vfp_add_qtest(NAME StatisticsReportTest TARGET statistics_report_test)
endif()

# 长稳（soak）测试：连续模式长时间跑真实链路，看轮次/失败/句柄/内存的增长趋势（NFR2.4）
# 时长由 VFP_SOAK_SECONDS 控制（CI 用 20 秒；现场 72h 长跑用 tools/soak.ps1）
if(MSVC)
    add_executable(soak_test tests/soak_test.cpp)
    target_link_libraries(soak_test PRIVATE vfp_core Qt6::Test)
    vfp_add_qtest(NAME SoakTest TARGET soak_test)
    set_tests_properties(SoakTest PROPERTIES ENVIRONMENT "VFP_SOAK_SECONDS=20")
endif()

# WS-19：后台存图队列与后台写库队列（有界/队列满/写失败兜底/退出排空/空闲合并）
if(MSVC)
    add_executable(async_write_queue_test tests/async_write_queue_test.cpp)
    target_link_libraries(async_write_queue_test PRIVATE vfp_core Qt6::Test)
    vfp_add_qtest(NAME AsyncWriteQueueTest TARGET async_write_queue_test)
    # 用例经 FlowExecutor/FlowScene 拉进 MVS 相机源节点，启动就需要 MvCameraControl.dll，
    # 还要 Qt 的 QSQLITE 驱动（sqldrivers 在 dist/VisionFlowPlatform）；与 GUI 用例同一套注入，
    # 否则干净环境直接 0xc0000135 或 Driver not loaded。
    set_tests_properties(AsyncWriteQueueTest PROPERTIES ENVIRONMENT_MODIFICATION
        "QT_PLUGIN_PATH=path_list_prepend:${CMAKE_CURRENT_SOURCE_DIR}/dist/VisionFlowPlatform;PATH=path_list_prepend:${CMAKE_CURRENT_SOURCE_DIR}/dist/VisionFlowPlatform")
endif()

# 最新帧队列纯数据契约（AG4a）：无需真机即可钉住有界/最新帧覆盖/帧号与丢帧计数
if(MSVC)
    add_executable(latest_frame_queue_test tests/latest_frame_queue_test.cpp)
    target_link_libraries(latest_frame_queue_test PRIVATE vfp_core Qt6::Test)
    vfp_add_qtest(NAME LatestFrameQueueTest TARGET latest_frame_queue_test)

    # WS-22：界面收图“最新一帧”信箱契约（每节点只留最新一帧、旧帧立即释放、合并唤醒、界面卡住内存不增长）
    add_executable(display_frame_mailbox_test tests/display_frame_mailbox_test.cpp)
    target_link_libraries(display_frame_mailbox_test PRIVATE vfp_core Qt6::Test)
    vfp_add_qtest(NAME DisplayFrameMailboxTest TARGET display_frame_mailbox_test)
    # 链接 vfp_core 会拉进 MVS 相机源节点，启动就需要 MvCameraControl.dll；
    # 与 GUI 用例同一套注入（dist/VisionFlowPlatform 进 PATH），否则干净环境直接 0xc0000135。
    set_tests_properties(DisplayFrameMailboxTest PROPERTIES
        ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:${CMAKE_CURRENT_SOURCE_DIR}/dist/VisionFlowPlatform")

    # OP-041：生产触发 FIFO 与预览 latest-only 分开；满队列拒绝而非覆盖。
    add_executable(production_frame_queue_test tests/production_frame_queue_test.cpp)
    target_include_directories(production_frame_queue_test PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/include)
    target_link_libraries(production_frame_queue_test PRIVATE vfp_domain Qt6::Core Qt6::Test)
    vfp_add_qtest(NAME ProductionFrameQueueTest TARGET production_frame_queue_test)

    # OP-040：相机 owner/句柄缓冲生命周期/预览-生产仲裁/关闭排空离线契约与模拟器。
    add_executable(camera_owner_contract_test tests/camera_owner_contract_test.cpp)
    target_include_directories(camera_owner_contract_test PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/include)
    target_link_libraries(camera_owner_contract_test PRIVATE vfp_domain Qt6::Core Qt6::Test)
    vfp_add_qtest(NAME CameraOwnerContractTest TARGET camera_owner_contract_test)
endif()

# 相机 IO 控制功能测试（🥉：MVS 数字 IO 逻辑 + 序列化 + 缺相机降级）
if(MSVC)
    add_executable(camera_io_test tests/camera_io_test.cpp)
    target_link_libraries(camera_io_test PRIVATE vfp_core Qt6::Test)
    vfp_add_qtest(NAME CameraIoTest TARGET camera_io_test)
endif()

# 集成测试 - 测试多算子组合的流程执行
if(MSVC)
    add_executable(integration_test tests/integration_test.cpp)
    target_link_libraries(integration_test PRIVATE vfp_core Qt6::Test)
    vfp_add_qtest(NAME IntegrationTest TARGET integration_test)
endif()

# GUI 用例公共环境：注入 Qt 平台插件与运行时 DLL 目录，不依赖调用方 shell 的 PATH；
# 否则（尤其自托管 runner / 干净环境）进程会在启动阶段就以 0xc0000135（找不到 DLL）失败。
function(vfp_configure_gui_test _vfp_test_name)
    if(CMAKE_VERSION VERSION_LESS 3.22)
        message(WARNING "${_vfp_test_name}: CMake < 3.22，跳过测试环境注入（可能因缺少 Qt 平台插件而失败）")
        return()
    endif()
    set(_vfp_mods
        "QT_PLUGIN_PATH=path_list_prepend:${CMAKE_CURRENT_SOURCE_DIR}/dist/VisionFlowPlatform"
        "PATH=path_list_prepend:${CMAKE_CURRENT_SOURCE_DIR}/dist/VisionFlowPlatform")
    if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/thirdparty/opencv/build/x64/vc16/bin")
        list(APPEND _vfp_mods
            "PATH=path_list_prepend:${CMAKE_CURRENT_SOURCE_DIR}/thirdparty/opencv/build/x64/vc16/bin")
    endif()
    set_tests_properties(${_vfp_test_name} PROPERTIES ENVIRONMENT_MODIFICATION "${_vfp_mods}")
endfunction()

# WS-23：按活动流程数分配 OpenCV 线程预算（公式 + 登记/注销 + 真执行器接线）
if(MSVC)
    add_executable(opencv_thread_policy_test tests/opencv_thread_policy_test.cpp)
    target_link_libraries(opencv_thread_policy_test PRIVATE vfp_core Qt6::Test Qt6::Widgets)
    vfp_add_qtest(NAME OpenCvThreadPolicyTest TARGET opencv_thread_policy_test)
    vfp_configure_gui_test(OpenCvThreadPolicyTest)
endif()

# WS-04：启动关闭设置（配置/校验/密码保护/自启动命令与注册表/启动编排 + 真实 MainWindow 启动路径）
if(MSVC)
    add_executable(startup_settings_test tests/startup_settings_test.cpp)
    target_link_libraries(startup_settings_test PRIVATE vfp_core Qt6::Test Qt6::Widgets)
    file(TO_CMAKE_PATH "${CMAKE_CURRENT_SOURCE_DIR}" VFP_STARTUP_SRC_DIR)
    target_compile_definitions(startup_settings_test PRIVATE SRC_DIR="${VFP_STARTUP_SRC_DIR}")
    vfp_add_qtest(NAME StartupSettingsTest TARGET startup_settings_test)
    vfp_configure_gui_test(StartupSettingsTest)
endif()

# WS-12：数据库保留天数放进软件设置（默认 30 天、越界拒绝保存、非法配置显式报因 + 设置对话框接线）
if(MSVC)
    add_executable(database_settings_test tests/database_settings_test.cpp)
    target_link_libraries(database_settings_test PRIVATE vfp_core Qt6::Test Qt6::Widgets)
    vfp_add_qtest(NAME DatabaseSettingsTest TARGET database_settings_test)
    vfp_configure_gui_test(DatabaseSettingsTest)
endif()

# WS-11：操作员看板（产量看板数值口径 + 运行界面控件渲染 + 与统计报表同源）
if(MSVC)
    add_executable(operator_board_test tests/operator_board_test.cpp)
    target_link_libraries(operator_board_test PRIVATE vfp_core Qt6::Test Qt6::Widgets)
    vfp_add_qtest(NAME OperatorBoardTest TARGET operator_board_test)
    vfp_configure_gui_test(OperatorBoardTest)
endif()

# WS-17：输出图像渲染图保存与存图间隔（渲染内容与界面一致；写盘走 WS-19 队列）
if(MSVC)
    add_executable(output_image_render_test tests/output_image_render_test.cpp)
    target_link_libraries(output_image_render_test PRIVATE vfp_core Qt6::Test Qt6::Widgets)
    vfp_add_qtest(NAME OutputImageRenderTest TARGET output_image_render_test)
    vfp_configure_gui_test(OutputImageRenderTest)
endif()

# OP-083：角色/写闸对菜单写入入口的收口回归（Operator 与写闸开启时写入入口置灰，只读视图保留）
if(MSVC)
    add_executable(permission_menu_test tests/permission_menu_test.cpp)
    target_link_libraries(permission_menu_test PRIVATE vfp_core Qt6::Test Qt6::Widgets)
    vfp_add_qtest(NAME PermissionMenuTest TARGET permission_menu_test)
    vfp_configure_gui_test(PermissionMenuTest)
endif()

# OP-063：运行界面控件 schema 复核（枚举/名称/JSON 往返、设计器控件库覆盖与添加、运行视图逐类型建控件）
if(MSVC)
    add_executable(runtime_control_schema_test tests/runtime_control_schema_test.cpp)
    target_link_libraries(runtime_control_schema_test PRIVATE vfp_core Qt6::Test Qt6::Widgets)
    vfp_add_qtest(NAME RuntimeControlSchemaTest TARGET runtime_control_schema_test)
    vfp_configure_gui_test(RuntimeControlSchemaTest)
endif()

# OP-064：运行界面多分辨率/DPI 缩放契约（画布等比缩放、固定栏 1:1、最小尺寸夹持、内层 Tab 让位、高 DPI 逻辑坐标不变）
if(MSVC)
    add_executable(runtime_interface_dpi_test tests/runtime_interface_dpi_test.cpp)
    target_link_libraries(runtime_interface_dpi_test PRIVATE vfp_core Qt6::Test Qt6::Widgets)
    vfp_add_qtest(NAME RuntimeInterfaceDpiTest TARGET runtime_interface_dpi_test)
    vfp_configure_gui_test(RuntimeInterfaceDpiTest)
endif()

# WS-06：图片路径写入轮次记录（DB 往返 / 旧库升级 / JSONL 兜底 / 真实流程轮末记录）
if(MSVC)
    add_executable(inspection_image_path_test tests/inspection_image_path_test.cpp)
    target_link_libraries(inspection_image_path_test PRIVATE vfp_core Qt6::Test Qt6::Widgets)
    vfp_add_qtest(NAME InspectionImagePathTest TARGET inspection_image_path_test)
    vfp_configure_gui_test(InspectionImagePathTest)
endif()

# WS-10：连续 NG 报警（纯逻辑闭锁/复位 + 配置读写与写闸 + 统计报表对话框控件）
if(MSVC)
    add_executable(consecutive_ng_test tests/consecutive_ng_test.cpp)
    target_link_libraries(consecutive_ng_test PRIVATE vfp_core Qt6::Test Qt6::Widgets)
    vfp_add_qtest(NAME ConsecutiveNgTest TARGET consecutive_ng_test)
    vfp_configure_gui_test(ConsecutiveNgTest)
endif()

# WS-07：方案自动切换表与全局触发“切换方案”（字符串校验/去重/DPAPI 口令/配置读写 + 真实 MainWindow 事务式切换）
if(MSVC)
    add_executable(scheme_switch_test tests/scheme_switch_test.cpp)
    target_link_libraries(scheme_switch_test PRIVATE vfp_core Qt6::Test Qt6::Widgets)
    file(TO_CMAKE_PATH "${CMAKE_CURRENT_SOURCE_DIR}" VFP_SCHEME_SWITCH_SRC_DIR)
    target_compile_definitions(scheme_switch_test PRIVATE SRC_DIR="${VFP_SCHEME_SWITCH_SRC_DIR}")
    vfp_add_qtest(NAME SchemeSwitchTest TARGET scheme_switch_test)
    vfp_configure_gui_test(SchemeSwitchTest)
endif()

# 模块编辑窗「自动重算」挂钩：参数控件变更 → 去抖 → 请求重算下游
# 需要 Qt6::Widgets（QTEST_MAIN 据此创建 QApplication），且不 show() 窗口，可在 CI 稳定运行
if(MSVC)
    add_executable(module_editor_test tests/module_editor_test.cpp)
    target_link_libraries(module_editor_test PRIVATE vfp_core Qt6::Test Qt6::Widgets)
    vfp_add_qtest(NAME ModuleEditorTest TARGET module_editor_test)
    vfp_configure_gui_test(ModuleEditorTest)
endif()

# 结果数据表：同一模块原地更新 / 失败可见 / CSV 导出
if(MSVC)
    add_executable(result_table_test tests/result_table_test.cpp)
    target_link_libraries(result_table_test PRIVATE vfp_core Qt6::Test Qt6::Widgets)
    vfp_add_qtest(NAME ResultTableTest TARGET result_table_test)
    vfp_configure_gui_test(ResultTableTest)
endif()

# 变量面板：引用表达式语法 / 同一模块原地更新 / 全局变量可见 / 插入到编辑控件
if(MSVC)
    add_executable(variable_panel_test tests/variable_panel_test.cpp)
    target_link_libraries(variable_panel_test PRIVATE vfp_core Qt6::Test Qt6::Widgets)
    vfp_add_qtest(NAME VariablePanelTest TARGET variable_panel_test)
    vfp_configure_gui_test(VariablePanelTest)
endif()

# 参数面板控件绑定：updateParamPanel 必须把每个参数写回它自己的控件（F-2/U-1 取证 + 契约）
# 需要 Qt6::Widgets（构造真实节点面板），且不 show() 窗口，可在 CI 稳定运行
if(MSVC)
    add_executable(param_panel_binding_test tests/param_panel_binding_test.cpp)
    target_link_libraries(param_panel_binding_test PRIVATE vfp_core Qt6::Test Qt6::Widgets)
    vfp_add_qtest(NAME ParamPanelBindingTest TARGET param_panel_binding_test)
    vfp_configure_gui_test(ParamPanelBindingTest)
endif()

# 辅助面板显隐持久化：键定义 + 跨重启往返（用例本身不需要 GUI，但同样链接 vfp_core，
# 因此仍需注入运行时 DLL 目录：干净环境下否则会在启动阶段以 0xc0000135 失败）
if(MSVC)
    add_executable(panel_visibility_test tests/panel_visibility_test.cpp)
    target_link_libraries(panel_visibility_test PRIVATE vfp_core Qt6::Test)
    vfp_add_qtest(NAME PanelVisibilityTest TARGET panel_visibility_test)
    vfp_configure_gui_test(PanelVisibilityTest)
endif()

# 算子搜索口径（FR1.7）：中文名/英文名/别名一处定义，画布 Ctrl+F 走真控件核对
if(MSVC)
    add_executable(node_search_test tests/node_search_test.cpp)
    target_link_libraries(node_search_test PRIVATE vfp_core Qt6::Test Qt6::Widgets)
    vfp_add_qtest(NAME NodeSearchTest TARGET node_search_test)
    vfp_configure_gui_test(NodeSearchTest)
endif()

# 崩溃恢复 / 自动保存：往返一致 / 真加载器可打开 / 坏文件拒收 / 未保存判定 / 干净退出清理
if(MSVC)
    add_executable(recovery_store_test tests/recovery_store_test.cpp)
    target_link_libraries(recovery_store_test PRIVATE vfp_core Qt6::Test Qt6::Widgets)
    vfp_add_qtest(NAME RecoveryStoreTest TARGET recovery_store_test)
    vfp_configure_gui_test(RecoveryStoreTest)
endif()

# 算子分组（FR1.9）：成员身份跨存盘/撤销保持 / 分组不改变执行 / 帧体跟随 / 编辑锁定
if(MSVC)
    add_executable(node_group_test tests/node_group_test.cpp)
    target_link_libraries(node_group_test PRIVATE vfp_core Qt6::Test Qt6::Widgets)
    vfp_add_qtest(NAME NodeGroupTest TARGET node_group_test)
    vfp_configure_gui_test(NodeGroupTest)
endif()

# 子图片段（FR15.10 设计期复用）：拓扑往返 / 重新发号与去重 / 原子性 / 一步撤销 / 粘完能跑
if(MSVC)
    add_executable(flow_snippet_test tests/flow_snippet_test.cpp)
    target_link_libraries(flow_snippet_test PRIVATE vfp_core Qt6::Test Qt6::Widgets)
    vfp_add_qtest(NAME FlowSnippetTest TARGET flow_snippet_test)
    vfp_configure_gui_test(FlowSnippetTest)
endif()

# 画布视觉与交互纵切（VM4.4 对标）：三次贝塞尔连线/箭头/命中区、节点卡片与拖拽幽灵、
# 工具拖入落点预览/对齐吸附/自动连线、端口磁吸释放与取消
if(MSVC)
    add_executable(flow_canvas_test tests/flow_canvas_test.cpp)
    target_link_libraries(flow_canvas_test PRIVATE vfp_core Qt6::Test Qt6::Widgets)
    vfp_add_qtest(NAME FlowCanvasTest TARGET flow_canvas_test)
    vfp_configure_gui_test(FlowCanvasTest)
endif()

# 运行期子流程（FR15.10）：定义校验 / extras 往返 / 内联执行次数 / 双调用点隔离 / 递归与未定义拒绝
if(MSVC)
    add_executable(subflow_test tests/subflow_test.cpp)
    target_link_libraries(subflow_test PRIVATE vfp_core Qt6::Test Qt6::Widgets)
    vfp_add_qtest(NAME SubFlowTest TARGET subflow_test)
    vfp_configure_gui_test(SubFlowTest)
endif()

# 画布编辑锁释放（2026-10-24 现场回归）：失败停止后执行器必须允许编辑，节点恢复可拖动
if(MSVC)
    add_executable(edit_lock_release_test tests/edit_lock_release_test.cpp)
    target_link_libraries(edit_lock_release_test PRIVATE vfp_core Qt6::Test Qt6::Widgets)
    vfp_add_qtest(NAME EditLockReleaseTest TARGET edit_lock_release_test)
    vfp_configure_gui_test(EditLockReleaseTest)
endif()

# 中途停止的轮次不得写成整轮 OK（2026-10-25 复核 P2-1）：中止轮无汇总行、完整轮有且 passed
if(MSVC)
    add_executable(round_abort_summary_test tests/round_abort_summary_test.cpp)
    target_link_libraries(round_abort_summary_test PRIVATE vfp_core Qt6::Test Qt6::Widgets)
    vfp_add_qtest(NAME RoundAbortSummaryTest TARGET round_abort_summary_test)
    vfp_configure_gui_test(RoundAbortSummaryTest)
endif()

# 打开方案后撤销栈必须为空（2026-10-25 复核 P2-2），且之后编辑仍能记能撤
if(MSVC)
    add_executable(undo_history_after_load_test tests/undo_history_after_load_test.cpp)
    target_link_libraries(undo_history_after_load_test PRIVATE vfp_core Qt6::Test Qt6::Widgets)
    vfp_add_qtest(NAME UndoHistoryAfterLoadTest TARGET undo_history_after_load_test)
    vfp_configure_gui_test(UndoHistoryAfterLoadTest)
endif()

# executeNode 异常出口收口（2026-10-25 复核 P2-5）：异常轮必须记 NG，不得写整轮 OK
if(MSVC)
    add_executable(node_exception_exit_test tests/node_exception_exit_test.cpp)
    target_link_libraries(node_exception_exit_test PRIVATE vfp_core Qt6::Test Qt6::Widgets)
    vfp_add_qtest(NAME NodeExceptionExitTest TARGET node_exception_exit_test)
    vfp_configure_gui_test(NodeExceptionExitTest)
endif()

# 被拒连线不得留撤销步（2026-10-25 复核 P3-11）：recordUndo 只在校验通过后调用
if(MSVC)
    add_executable(rejected_connection_undo_test tests/rejected_connection_undo_test.cpp)
    target_link_libraries(rejected_connection_undo_test PRIVATE vfp_core Qt6::Test Qt6::Widgets)
    vfp_add_qtest(NAME RejectedConnectionUndoTest TARGET rejected_connection_undo_test)
    vfp_configure_gui_test(RejectedConnectionUndoTest)
endif()

# 每线程数据库连接的生命周期（2026-10-25 复核 P3-10）：线程退出后连接必须摘除
if(MSVC)
    add_executable(db_thread_connection_cleanup_test tests/db_thread_connection_cleanup_test.cpp)
    target_link_libraries(db_thread_connection_cleanup_test PRIVATE vfp_core Qt6::Test Qt6::Widgets)
    vfp_add_qtest(NAME DbThreadConnectionCleanupTest TARGET db_thread_connection_cleanup_test)
    vfp_configure_gui_test(DbThreadConnectionCleanupTest)
endif()

# 相机线程池任务在飞账（2026-10-25 复核 P2-3）：关相机前必须等任务排空
if(MSVC)
    add_executable(camera_task_ledger_test tests/camera_task_ledger_test.cpp)
    target_link_libraries(camera_task_ledger_test PRIVATE vfp_core Qt6::Test Qt6::Widgets)
    vfp_add_qtest(NAME CameraTaskLedgerTest TARGET camera_task_ledger_test)
    vfp_configure_gui_test(CameraTaskLedgerTest)
endif()

# 全局相机关闭的消费者闸（2026-10-25 复核 P2-4）：有消费者时拒绝拆句柄
if(MSVC)
    add_executable(global_camera_consumer_gate_test tests/global_camera_consumer_gate_test.cpp)
    target_link_libraries(global_camera_consumer_gate_test PRIVATE vfp_core Qt6::Test Qt6::Widgets)
    vfp_add_qtest(NAME GlobalCameraConsumerGateTest TARGET global_camera_consumer_gate_test)
    vfp_configure_gui_test(GlobalCameraConsumerGateTest)
endif()

# 未知设备类型不得留幽灵设备（2026-10-25 复核 P3-12）
if(MSVC)
    add_executable(comm_device_ghost_test tests/comm_device_ghost_test.cpp)
    target_link_libraries(comm_device_ghost_test PRIVATE vfp_core Qt6::Test Qt6::Widgets)
    vfp_add_qtest(NAME CommDeviceGhostTest TARGET comm_device_ghost_test)
    vfp_configure_gui_test(CommDeviceGhostTest)
endif()

# OpenCV 桥接深度保真（2026-10-25 复核 P1-1/P2-1）：16 位图不得被拆字节对、非 8U 不得被饱和截断
if(MSVC)
    add_executable(opencv_bridge_test tests/opencv_bridge_test.cpp)
    target_link_libraries(opencv_bridge_test PRIVATE vfp_core Qt6::Test Qt6::Widgets)
    vfp_add_qtest(NAME OpencvBridgeTest TARGET opencv_bridge_test)
    vfp_configure_gui_test(OpencvBridgeTest)
endif()

# 训练环境探测（2026-10-29）
if(MSVC)
    add_executable(training_runner_test tests/training_runner_test.cpp)
    target_link_libraries(training_runner_test PRIVATE vfp_core Qt6::Test Qt6::Widgets)
    vfp_add_qtest(NAME TrainingRunnerTest TARGET training_runner_test)
    vfp_configure_gui_test(TrainingRunnerTest)
endif()

# 检测框标注核心（2026-10-28）
if(MSVC)
    add_executable(yolo_annotation_test tests/yolo_annotation_test.cpp)
    target_link_libraries(yolo_annotation_test PRIVATE vfp_core Qt6::Test Qt6::Widgets)
    vfp_add_qtest(NAME YoloAnnotationTest TARGET yolo_annotation_test)
    vfp_configure_gui_test(YoloAnnotationTest)
endif()

# 方案依赖打包（2026-10-28）
if(MSVC)
    add_executable(project_packager_test tests/project_packager_test.cpp)
    target_link_libraries(project_packager_test PRIVATE vfp_core Qt6::Test Qt6::Widgets)
    vfp_add_qtest(NAME ProjectPackagerTest TARGET project_packager_test)
    vfp_configure_gui_test(ProjectPackagerTest)
endif()

# 流水线计数核心（2026-10-28）：跟踪 ID 与过线去重
if(MSVC)
    add_executable(object_counting_test tests/object_counting_test.cpp)
    target_link_libraries(object_counting_test PRIVATE vfp_core Qt6::Test Qt6::Widgets)
    vfp_add_qtest(NAME ObjectCountingTest TARGET object_counting_test)
    vfp_configure_gui_test(ObjectCountingTest)
endif()

# 训练评估（2026-10-27）：准确率/混淆矩阵与可复现性
if(MSVC)
    add_executable(training_eval_test tests/training_eval_test.cpp)
    target_link_libraries(training_eval_test PRIVATE vfp_core Qt6::Test Qt6::Widgets)
    vfp_add_qtest(NAME TrainingEvalTest TARGET training_eval_test)
    vfp_configure_gui_test(TrainingEvalTest)
endif()

# 特征检索（2026-10-27）：图库持久化与检索排序
if(MSVC)
    add_executable(feature_index_test tests/feature_index_test.cpp)
    target_link_libraries(feature_index_test PRIVATE vfp_core Qt6::Test Qt6::Widgets)
    vfp_add_qtest(NAME FeatureIndexTest TARGET feature_index_test)
    vfp_configure_gui_test(FeatureIndexTest)
endif()

# 计算后端（2026-10-27）：T-API 透明加速的开关与正确性
if(MSVC)
    add_executable(compute_backend_test tests/compute_backend_test.cpp)
    target_link_libraries(compute_backend_test PRIVATE vfp_core Qt6::Test Qt6::Widgets)
    vfp_add_qtest(NAME ComputeBackendTest TARGET compute_backend_test)
    vfp_configure_gui_test(ComputeBackendTest)
endif()

# 脚本图像 I/O 契约（2026-10-27）
if(MSVC)
    add_executable(script_image_io_test tests/script_image_io_test.cpp)
    target_link_libraries(script_image_io_test PRIVATE vfp_core Qt6::Test Qt6::Widgets)
    vfp_add_qtest(NAME ScriptImageIoTest TARGET script_image_io_test)
    vfp_configure_gui_test(ScriptImageIoTest)
endif()

# UI 守卫（2026-10-26）：标注类别名白名单 + 导出写检查
if(MSVC)
    add_executable(ui_guards_test tests/ui_guards_test.cpp)
    target_link_libraries(ui_guards_test PRIVATE vfp_core Qt6::Test Qt6::Widgets)
    # P1 静态守卫腿要读 src/MainWindow.cpp（MainWindow 太重无法在 CI 实例化）
    file(TO_CMAKE_PATH "${CMAKE_CURRENT_SOURCE_DIR}" VFP_UI_GUARD_SRC_DIR)
    target_compile_definitions(ui_guards_test PRIVATE
        SRC_DIR="${VFP_UI_GUARD_SRC_DIR}")
    vfp_add_qtest(NAME UiGuardsTest TARGET ui_guards_test)
    vfp_configure_gui_test(UiGuardsTest)

    add_executable(reliability_regression_test tests/reliability_regression_test.cpp)
    target_link_libraries(reliability_regression_test PRIVATE vfp_core Qt6::Test Qt6::Widgets Qt6::Network)
    target_compile_definitions(reliability_regression_test PRIVATE SRC_DIR="${VFP_UI_GUARD_SRC_DIR}")
    vfp_add_qtest(NAME ReliabilityRegressionTest TARGET reliability_regression_test)
    vfp_configure_gui_test(ReliabilityRegressionTest)
endif()

# 测量簇静默绿灯守卫（2026-10-25 复核 P2-4）：内层 HALCON 异常不得再判绿
if(MSVC)
    add_executable(measure_green_guard_test tests/measure_green_guard_test.cpp)
    target_link_libraries(measure_green_guard_test PRIVATE vfp_core Qt6::Test Qt6::Widgets)
    vfp_add_qtest(NAME MeasureGreenGuardTest TARGET measure_green_guard_test)
    vfp_configure_gui_test(MeasureGreenGuardTest)
endif()

# 良率目标监控（P1-11）：闭锁只报一次 / 恢复重置 / 滚动窗口 / 最小样本 / 配置变更重置
if(MSVC)
    add_executable(yield_monitor_test tests/yield_monitor_test.cpp)
    target_link_libraries(yield_monitor_test PRIVATE vfp_core Qt6::Test)
    vfp_add_qtest(NAME YieldMonitorTest TARGET yield_monitor_test)
    vfp_configure_gui_test(YieldMonitorTest)
endif()

# 定时导出（P1-11 收尾）：到点判定 / 原子落盘 / 保留清理 / 配置往返（不污染用户配置）
if(MSVC)
    add_executable(report_auto_export_test tests/report_auto_export_test.cpp)
    target_link_libraries(report_auto_export_test PRIVATE vfp_core Qt6::Test)
    vfp_add_qtest(NAME ReportAutoExportTest TARGET report_auto_export_test)
    vfp_configure_gui_test(ReportAutoExportTest)
endif()

# 方案加密 / 只读导出（G-P1-10）：AES-256-CTR KAT + 信封 round-trip / 错误口令拒绝 / 篡改拒绝
if(MSVC)
    add_executable(scheme_package_test tests/scheme_package_test.cpp)
    target_link_libraries(scheme_package_test PRIVATE vfp_core Qt6::Test)
    vfp_add_qtest(NAME SchemePackageTest TARGET scheme_package_test)
endif()

# 国际化（G-P1-5）：验证 visionflow_en.qm 加载并翻译关键源文（tr → .ts → .qm 闭环）
if(MSVC)
    add_executable(i18n_test tests/i18n_test.cpp)
    target_link_libraries(i18n_test PRIVATE vfp_core Qt6::Test)
    # 确保 .qm 已生成并部署到运行目录（Qt6::Test 已带入 Qt6::Core）
    add_dependencies(i18n_test VisionFlowPlatform)
    # 静态闸要读 .ts 原文（unfinished/空译文判红），把源文件路径编进来
    target_compile_definitions(i18n_test PRIVATE VFP_TS_PATH="${VFP_TS}")
    vfp_add_qtest(NAME I18nTest TARGET i18n_test)
endif()

# 数据库跨线程访问测试（QSqlDatabase 线程亲和性 / 每线程独立连接）
if(MSVC)
    add_executable(database_test tests/database_test.cpp)
    target_link_libraries(database_test PRIVATE vfp_core Qt6::Test)
    vfp_add_qtest(NAME DatabaseTest TARGET database_test)
endif()

# 场景编辑性能测试（NFR1.1：撤销快照 / 连线创建 随规模变化）
if(MSVC)
    add_executable(perf_test tests/perf_test.cpp)
    target_link_libraries(perf_test PRIVATE vfp_core Qt6::Test)
    vfp_add_qtest(NAME PerfTest TARGET perf_test)
endif()

# 脚本执行安全策略单元测试（语言白名单 / 解释器隔离 / 环境清理 / 审计 / 总开关）
if(MSVC)
    add_executable(script_security_test tests/script_security_test.cpp)
    # Qt6::Widgets 显式显链：审批死锁腿需要 QApplication（2026-11-12）
target_link_libraries(script_security_test PRIVATE vfp_core Qt6::Test Qt6::Widgets)
    vfp_add_qtest(NAME ScriptSecurityPolicyTest TARGET script_security_test)
endif()

# 出厂默认口令 → 写操作闸（A1-①）：权限收口、改密解锁、方案落盘拒绝
if(MSVC)
    add_executable(factory_password_guard_test tests/factory_password_guard_test.cpp)
    target_link_libraries(factory_password_guard_test PRIVATE vfp_core Qt6::Test)
    vfp_add_qtest(NAME FactoryPasswordGuardTest TARGET factory_password_guard_test)
endif()

# 受限令牌组合探针（诊断用，非测试用例）：把 {去特权} × {管理员SID deny-only} × {低完整性}
# × {受限SID列表} 的组合跑成矩阵，用于定位 STATUS_DLL_INIT_FAILED(0xC0000142) 的成因。
# 纯 Win32、不链接 Qt/vfp_core（避免被测沙箱之外的因素干扰），也不注册为 ctest 用例。
if(MSVC)
    add_executable(restricted_token_probe tests/restricted_token_probe.cpp)
    target_compile_options(restricted_token_probe PRIVATE /utf-8)
endif()

# 通讯回写链路：本机回环模拟 PLC（QTcpServer）→ TCP 客户端 → 「发送数据」算子回写
if(MSVC)
    add_executable(comm_writeback_test tests/comm_writeback_test.cpp)
    target_link_libraries(comm_writeback_test PRIVATE vfp_core Qt6::Test)
    vfp_add_qtest(NAME CommWritebackTest TARGET comm_writeback_test)
endif()

# Omron FINS（VM 4.4 B5-1）：协议编解码逐字节 + 本机回环（QTcpServer / QUdpSocket 模拟 PLC）
# 的节点地址握手、读轮询与寄存器值上报。不连真机（真机口径留现场联调）。
# B5-2 起同套件还覆盖 FINS 配置对话框的字段往返（QTEST_MAIN 需要 QApplication ⇒ Widgets）。
if(MSVC)
    add_executable(fins_test tests/fins_test.cpp)
    target_link_libraries(fins_test PRIVATE vfp_core Qt6::Test Qt6::Widgets)
    vfp_add_qtest(NAME FinsTest TARGET fins_test)
    vfp_configure_gui_test(FinsTest)
endif()

# 通信监听地址解析（177 行）：纯解析器行为面（不碰网络）——空参=默认全网卡、
# 显式 IP 字面量直通、非法配置拒绝（不静默回落）、主机名不解析
add_executable(comm_bind_test tests/comm_bind_test.cpp)
target_link_libraries(comm_bind_test PRIVATE vfp_core Qt6::Test)
vfp_add_qtest(NAME CommBindTest TARGET comm_bind_test)

# 方案内文件路径面（179 行，客户报告 P1-1②）：纯解析/分类/审查面——不碰文件内容，
# 只判形态，相对路径与目录内外判定可在真空座上打钉
add_executable(project_paths_test tests/project_paths_test.cpp)
target_link_libraries(project_paths_test PRIVATE vfp_core Qt6::Test)
vfp_add_qtest(NAME ProjectPathsTest TARGET project_paths_test)

# 缓存清理登记账（180 行词条切片 A 从 FlowExecutor 抽出）：纯账簿行为面——
# 记账 / 摘账 / 键用即止，不建流图（账簿不感知图形态），五腿在真空座打钉
add_executable(flow_cache_purge_ledger_test tests/flow_cache_purge_ledger_test.cpp)
target_link_libraries(flow_cache_purge_ledger_test PRIVATE vfp_core Qt6::Test)
vfp_add_qtest(NAME FlowCachePurgeLedgerTest TARGET flow_cache_purge_ledger_test)

# 执行控制判定策略（180 行词条切片 B 首抽从 MainWindow 四控制槽抽出的判定核）：
# 纯判定面——Intent 六值三判定位，无控件无执行器（表现留在既有位）
add_executable(execution_control_policy_test tests/execution_control_policy_test.cpp)
target_link_libraries(execution_control_policy_test PRIVATE vfp_core Qt6::Test)
vfp_add_qtest(NAME ExecutionControlPolicyTest TARGET execution_control_policy_test)

# 菜单对话框路由面（180 行词条切片 B 第二抽从 MainWindow 通讯/系统菜单接线抽出）：
# 路由语义面——固定键透传、懒构造、场景缺失守卫，五腿在真空座打钉（无 MainWindow 无对话框）
add_executable(aux_dialog_menu_router_test tests/aux_dialog_menu_router_test.cpp)
target_link_libraries(aux_dialog_menu_router_test PRIVATE vfp_core Qt6::Test)
vfp_add_qtest(NAME AuxDialogMenuRouterTest TARGET aux_dialog_menu_router_test)

# 模块编辑器登记簿（180 行词条切片 B 对话框族首抽从 MainWindow openModuleEditor 抽出）：
# 「一算子一窗」单一实例簿——命中刷新/缺失建窗/destroyed 摘除，键用即止不建编辑窗（真空座）
add_executable(module_editor_registry_test tests/module_editor_registry_test.cpp)
target_link_libraries(module_editor_registry_test PRIVATE vfp_core Qt6::Test)
vfp_add_qtest(NAME ModuleEditorRegistryTest TARGET module_editor_registry_test)

# UI 文本表应用器（词条切片 B 就地链首抽从 MainWindow retranslateUi 抽出）：
# 双语文本对注册与语言一跳分派，应用序=注册序（真空座，目标用裸窗件）
add_executable(ui_translator_test tests/ui_translator_test.cpp)
target_link_libraries(ui_translator_test PRIVATE vfp_core Qt6::Test)
vfp_add_qtest(NAME UITranslatorTest TARGET ui_translator_test)

# 手册路径解析器（词条切片 B 帮族首抽从 MainWindow openManualDialog 抽出）：
# 候选链四式恒序 + 首个存在且可读者胜出 + qrc 兜底（真空座，QTemporaryDir 真文件）
add_executable(manual_path_resolver_test tests/manual_path_resolver_test.cpp)
target_link_libraries(manual_path_resolver_test PRIVATE vfp_core Qt6::Test)
vfp_add_qtest(NAME ManualPathResolverTest TARGET manual_path_resolver_test)

# 轮变量供给面（切片 B 变量族首抽，从 MainWindow 抽出）：变量域两出口纯装配
# （上报 payload 与引用菜单文本；两源两出口普通容器直给）
add_executable(round_variable_feed_test tests/round_variable_feed_test.cpp)
target_link_libraries(round_variable_feed_test PRIVATE vfp_core Qt6::Test)
vfp_add_qtest(NAME RoundVariableFeedTest TARGET round_variable_feed_test)

# 算子图标调色板面（词条切片 B 图标族首抽，从 MainWindow 抽出）：
# 类别色语义表与圆标合成（像素级真渲染腿座，需 Qt6::Widgets；QTEST_MAIN 据此建 QApplication）
if(MSVC)
    add_executable(node_icon_palette_test tests/node_icon_palette_test.cpp)
    target_link_libraries(node_icon_palette_test PRIVATE vfp_core Qt6::Test Qt6::Widgets)
    vfp_add_qtest(NAME NodeIconPaletteTest TARGET node_icon_palette_test)
    vfp_configure_gui_test(NodeIconPaletteTest)
endif()

# 标定板生成面（P2 工具菜单）：mm+DPI → 像素尺寸、棋盘格/圆点板像素断言、保存往返。
# 走真 QImage/QPainter 渲染腿，需 Qt6::Widgets（QTEST_MAIN 据此建 QApplication）。
if(MSVC)
    add_executable(calibration_board_test tests/calibration_board_test.cpp)
    target_link_libraries(calibration_board_test PRIVATE vfp_core Qt6::Test Qt6::Widgets)
    vfp_add_qtest(NAME CalibrationBoardTest TARGET calibration_board_test)
    vfp_configure_gui_test(CalibrationBoardTest)
endif()

# 异常信息收集面（P2 工具菜单）：日志尾部裁剪、报告字段、UTF-8 导出往返与错误上下文。
# 纯文本处理，但同样链接 vfp_core，需注入运行时 DLL 目录。
if(MSVC)
    add_executable(diagnostics_collector_test tests/diagnostics_collector_test.cpp)
    target_link_libraries(diagnostics_collector_test PRIVATE vfp_core Qt6::Test Qt6::Widgets)
    vfp_add_qtest(NAME DiagnosticsCollectorTest TARGET diagnostics_collector_test)
    vfp_configure_gui_test(DiagnosticsCollectorTest)

    add_executable(calibration_wizard_test tests/calibration_wizard_test.cpp)
    target_link_libraries(calibration_wizard_test PRIVATE vfp_core Qt6::Test Qt6::Widgets)
    vfp_add_qtest(NAME CalibrationWizardTest TARGET calibration_wizard_test)
    vfp_configure_gui_test(CalibrationWizardTest)

    add_executable(deepocr_selftest_test tests/deepocr_selftest_test.cpp)
    target_link_libraries(deepocr_selftest_test PRIVATE vfp_core Qt6::Test Qt6::Widgets)
    vfp_add_qtest(NAME DeepOcrToolTest TARGET deepocr_selftest_test)
    vfp_configure_gui_test(DeepOcrToolTest)
endif()

# 图像/文本纯数据面无 GUI 依赖，只链 Core + Test
add_executable(fit_robust_test tests/fit_robust_test.cpp)
target_link_libraries(fit_robust_test PRIVATE vfp_core Qt6::Test)
vfp_add_qtest(NAME FitRobustTest TARGET fit_robust_test)
# FitRobust.cpp 被并进 unity 单元后与 MVS 相机源同 obj ⇒ 启动即需 MvCameraControl.dll。
# 与 SingleOutputPortTest 同一套注入（dist/VisionFlowPlatform 进 PATH），否则干净环境 0xc0000135。
set_tests_properties(FitRobustTest PROPERTIES
    ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:${CMAKE_CURRENT_SOURCE_DIR}/dist/VisionFlowPlatform")

# 拟合点集订阅 + 初始化类型（VM「图形生成 → 直线/圆」）：订阅优先、不回退图像、XLD/Region/
# Point/卡尺点集四种载体、全局法 vs 局部最优的选点差异。
add_executable(fit_point_sourcing_test tests/fit_point_sourcing_test.cpp)
target_link_libraries(fit_point_sourcing_test PRIVATE vfp_core Qt6::Test Qt6::Widgets)
vfp_add_qtest(NAME FitPointSourcingTest TARGET fit_point_sourcing_test)
vfp_configure_gui_test(FitPointSourcingTest)

# 线线测量（VM「几何测量 → 线线测量」）：绘制/订阅两条直线，交点、夹角、带符号角度、绝对距离。
add_executable(line_line_measure_test tests/line_line_measure_test.cpp)
target_link_libraries(line_line_measure_test PRIVATE vfp_core Qt6::Test Qt6::Widgets)
vfp_add_qtest(NAME LineLineMeasureTest TARGET line_line_measure_test)
vfp_configure_gui_test(LineLineMeasureTest)

# 线圆测量（VM「几何测量 → 线圆测量」）：相离/相切/相交三类交点、垂足与圆心到直线距离。
add_executable(line_circle_measure_test tests/line_circle_measure_test.cpp)
target_link_libraries(line_circle_measure_test PRIVATE vfp_core Qt6::Test Qt6::Widgets)
vfp_add_qtest(NAME LineCircleMeasureTest TARGET line_circle_measure_test)
vfp_configure_gui_test(LineCircleMeasureTest)

# 圆圆测量（VM「几何测量 → 圆圆测量」）：五档位置关系、0/1/2 个交点、圆心距。
add_executable(circle_circle_measure_test tests/circle_circle_measure_test.cpp)
target_link_libraries(circle_circle_measure_test PRIVATE vfp_core Qt6::Test Qt6::Widgets)
vfp_add_qtest(NAME CircleCircleMeasureTest TARGET circle_circle_measure_test)
vfp_configure_gui_test(CircleCircleMeasureTest)

# 图上游闭包游走面（词条切片 B 图谱族首抽，从 MainWindow 抽出）：
# 输入端口连线递归上溯真图座（实点 + 手工 Connection，无场景无 HALCON 图）
add_executable(upstream_walk_test tests/upstream_walk_test.cpp)
target_link_libraries(upstream_walk_test PRIVATE vfp_core Qt6::Test)
vfp_add_qtest(NAME UpstreamWalkTest TARGET upstream_walk_test)

# 执行器所有权契约座（切片 C 立项书 P0 期）：谁持谁、谁必须先释放——四腿可执行断言
# （全局单例登记与置空、析构后置清活节点归属指针、解绑不清归属、触发面按身份配对注销）
if(MSVC)
    add_executable(flow_executor_ownership_test tests/flow_executor_ownership_test.cpp)
    target_link_libraries(flow_executor_ownership_test PRIVATE vfp_core Qt6::Test Qt6::Widgets)
    vfp_add_qtest(NAME FlowExecutorOwnershipTest TARGET flow_executor_ownership_test)
    vfp_configure_gui_test(FlowExecutorOwnershipTest)
endif()

# 节点身份体与参数内核随快照共享化（切片 C 立项书 P2 期段一）：
# 壳先亡时状态仍可读（立项书 §13.1 净收益）的双腿座（身份腿＋参数内核腿）；
# 场景与快照句柄走堆，显式控制「先杀壳、再释句柄」的顺序（M-2 断言在用例内临时关闭并恢复）。
# 红臂破坏位 = captureGraphSnapshot 的身份列填充（塞空指针）⇒ 身份腿腿红、参数内核腿原样绿。
if(MSVC)
    add_executable(node_state_body_test tests/node_state_body_test.cpp)
    target_link_libraries(node_state_body_test PRIVATE vfp_core Qt6::Test Qt6::Widgets)
    vfp_add_qtest(NAME NodeStateBodyTest TARGET node_state_body_test)
    vfp_configure_gui_test(NodeStateBodyTest)
endif()

# ROI 交互判定面（词条切片 B 图元族首抽，从显示窗抽出）：手柄命中与拖拽映射的纯几何座
# （五腿按形状族分腿；不需 GUI 与 HALCON 图）
add_executable(roi_geometry_test tests/roi_geometry_test.cpp)
target_link_libraries(roi_geometry_test PRIVATE vfp_core Qt6::Test)
vfp_add_qtest(NAME RoiGeometryTest TARGET roi_geometry_test)

# 夹具校验面（词条切片 B 夹具族首抽，从场景图抽出）：载入侧校验与降级与写入侧两道闸的
# 唯一口径座（八腿纯数据断言；不需 GUI 与图形栈）
add_executable(fixture_validation_test tests/fixture_validation_test.cpp)
target_link_libraries(fixture_validation_test PRIVATE vfp_core Qt6::Test)
vfp_add_qtest(NAME FixtureValidationTest TARGET fixture_validation_test)

# OP-011 图文档 v1（纯 QtCore 值类型，不链 vfp_core 以证明无 GUI 依赖）
add_executable(graph_document_test tests/graph_document_test.cpp)
target_include_directories(graph_document_test PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/include)
target_link_libraries(graph_document_test PRIVATE Qt6::Core Qt6::Test)
vfp_add_qtest(NAME GraphDocumentTest TARGET graph_document_test)

# OP-020 纯计划编译目标：只链 vfp_domain/QtCore/QtTest，不引入 GUI 或 vfp_core
add_executable(plan_compiler_test tests/plan_compiler_test.cpp)
target_include_directories(plan_compiler_test PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/include)
target_link_libraries(plan_compiler_test PRIVATE vfp_domain Qt6::Core Qt6::Test)
vfp_add_qtest(NAME PlanCompilerTest TARGET plan_compiler_test)

# OP-020 无界面回放腿：需要 vfp_core 里的在册算子实现，但不创建 FlowScene/FlowExecutor
add_executable(plan_replay_test tests/plan_replay_test.cpp)
target_link_libraries(plan_replay_test PRIVATE vfp_core Qt6::Test)
# 示例工程验收：测试从源码树定位 examples/*.vfp（与安装目录无关，部署拷贝另由 deploy.ps1 负责）
file(TO_CMAKE_PATH "${CMAKE_CURRENT_SOURCE_DIR}" VFP_PLAN_REPLAY_SRC_DIR)
target_compile_definitions(plan_replay_test PRIVATE SRC_DIR="${VFP_PLAN_REPLAY_SRC_DIR}")
vfp_add_qtest(NAME PlanReplayTest TARGET plan_replay_test)

# OP-022 纯轮次结果/输出端口契约，只链 vfp_domain + QtCore/QtTest
add_executable(round_result_port_test tests/round_result_port_test.cpp)
target_include_directories(round_result_port_test PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/include)
target_link_libraries(round_result_port_test PRIVATE vfp_domain Qt6::Core Qt6::Test)
vfp_add_qtest(NAME RoundResultPortTest TARGET round_result_port_test)

# OP-023 六类输入新旧差异报告：旧链(FlowExecutor)+新链(ExecutionPlan/纯算子)，均本地内存
add_executable(op023_diff_report_test tests/op023_diff_report_test.cpp)
target_include_directories(op023_diff_report_test PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/include)
target_link_libraries(op023_diff_report_test PRIVATE vfp_core Qt6::Test Qt6::Widgets)
vfp_add_qtest(NAME Op023DiffReportTest TARGET op023_diff_report_test)

# OP-024 真实 MainWindow 菜单动作/多流程开关/单次发起 UI 冒烟（专用无模态测试会话）
add_executable(mainwindow_plan_ui_test tests/mainwindow_plan_ui_test.cpp)
target_include_directories(mainwindow_plan_ui_test PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/include)
target_link_libraries(mainwindow_plan_ui_test PRIVATE vfp_core Qt6::Test Qt6::Widgets)
target_compile_definitions(mainwindow_plan_ui_test PRIVATE
    SRC_DIR="${VFP_UI_GUARD_SRC_DIR}")
vfp_add_qtest(NAME MainWindowPlanUiTest TARGET mainwindow_plan_ui_test)
vfp_configure_gui_test(MainWindowPlanUiTest)

# OP-013 首个独立 domain 目标：只链 vfp_domain + QtTest，不链 vfp_core/GUI 实现
add_executable(domain_contract_test tests/domain_contract_test.cpp)
target_link_libraries(domain_contract_test PRIVATE vfp_domain Qt6::Test)
vfp_add_qtest(NAME DomainContractTest TARGET domain_contract_test)

# 运行上下文块（词条切片 C 立项书 P2a 期：块与承载）：状态与模式与上下文存在性与取消信号四项，
# 互斥量为叶子；本座钉取消等待的三条语义（停则醒、暂停不扣预算、正常耗时返回真）
add_executable(flow_run_context_test tests/flow_run_context_test.cpp)
target_link_libraries(flow_run_context_test PRIVATE vfp_core Qt6::Test)
vfp_add_qtest(NAME FlowRunContextTest TARGET flow_run_context_test)

# 算子侧归属接线座（词条切片 C P2c 期）：节点上下文与执行器同源、析构后清空、未接管空槽、单例兜底
add_executable(node_run_context_test tests/node_run_context_test.cpp)
target_link_libraries(node_run_context_test PRIVATE vfp_core Qt6::Test Qt6::Widgets)
vfp_add_qtest(NAME NodeRunContextTest TARGET node_run_context_test)
vfp_configure_gui_test(NodeRunContextTest)

# 执行器生命周期令牌（词条切片 C P3a 期）：令牌拥有执行器本体，释放即收尾（停止＋有界等待＋回收）
add_executable(flow_executor_token_test tests/flow_executor_token_test.cpp)
target_link_libraries(flow_executor_token_test PRIVATE vfp_core Qt6::Test)
vfp_add_qtest(NAME FlowExecutorTokenTest TARGET flow_executor_token_test)

# 寄存器值换算口径座（词条切片 B 寄存器族首抽）：两节点类各一份的逐行同码私有实现并入
# 寄存器字节序面（口径只此一处）；本座直接钉换算表与长度守卫与未知类型处置
add_executable(register_value_parse_test tests/register_value_parse_test.cpp)
target_link_libraries(register_value_parse_test PRIVATE vfp_core Qt6::Test)
vfp_add_qtest(NAME RegisterValueParseTest TARGET register_value_parse_test)

# OpenCV 桥接与节点算法验证（24 条 CHECK：HImage↔cv::Mat 双向 + 阈值/Blob/形态学/边缘/拟合/
# 模板匹配/卡尺/标定/条码/OCR/运算/旋转/统计）。原先只挂在 if(VFP_BUILD_TESTS) 里——该选项默认
# OFF 且 tools/ci.ps1 的配置命令不传 -D，故默认配置下连目标都不进解决方案（见推进计划 §3.2 结论 E）。
if(MSVC)
    add_executable(opencv_nodes_test tests/opencv_nodes_test.cpp src/OpencvUtil.cpp)
    target_include_directories(opencv_nodes_test PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/include ${OpenCV_INCLUDE_DIRS})
    # OpencvUtil/ImageFrame 依赖 QtCore/QtGui 头文件（QImage/ImageFrame），不依赖 HALCON
    target_link_libraries(opencv_nodes_test PRIVATE ${OpenCV_LIBS} Qt6::Gui Qt6::Core)
    if(TARGET ZXing::ZXing)
        target_link_libraries(opencv_nodes_test PRIVATE ZXing::ZXing)
    endif()
    if(TARGET Tesseract::libtesseract)
        target_link_libraries(opencv_nodes_test PRIVATE Tesseract::libtesseract)
        target_include_directories(opencv_nodes_test PRIVATE
            "${CMAKE_CURRENT_SOURCE_DIR}/thirdparty/tesseract/include")
    endif()
    if(MSVC)
        target_compile_options(opencv_nodes_test PRIVATE /utf-8)
    endif()
    # 不套 vfp_add_qtest：它是裸 main() + std::printf，不是 QtTest 形态，run_qtest.cmake 的
    # "无 Totals / 有 failed / 0 passed 即判红"三道闸读的是 QtTest 落盘口径，对它不适用。
    # 两把闸各自都能单独变红（实测四态见推进计划 §3.5）：退出码 —— 摘掉下面的正则后
    # exit=1 即 ***Failed；正则 —— 设了它 ctest 就以匹配为准（exit=1 但仍打印 ALL PASSED 会判
    # Passed），它补的是"exit=0 而汇总行缺失"这条退出码抓不到的静默形态。
    # 覆盖数下限（§3.40）：exe 里 g_checked==0 时汇总行改印 NO CHECKS RUN 并 return 1 ——
    # 正因为上一句"以匹配为准"，那一路上面这个正则必须不匹配，否则 0 项检查仍是 Passed。
    add_test(NAME OpencvNodesTest COMMAND opencv_nodes_test)
    set_tests_properties(OpencvNodesTest PROPERTIES
        PASS_REGULAR_EXPRESSION "ALL PASSED")
endif()

# ---------------------------------------------------------------
# 测试运行环境
# ---------------------------------------------------------------
# 测试可执行文件位于 build/bin/<config>，而 Qt 运行库与插件（platforms /
# sqldrivers）随发行目录 dist/VisionFlowPlatform 部署。若不显式指定，
# Qt 找不到 QSQLITE 驱动 → 数据库测试报 "can not load requested driver"。
if(MSVC)
    set(VFP_DEPLOY_DIR "${CMAKE_CURRENT_SOURCE_DIR}/dist/VisionFlowPlatform")
    set(VFP_TESTS NodeCoreTest OpencvSerializationTest IntegrationTest DatabaseTest PerfTest
                  ScriptSecurityPolicyTest CommWritebackTest OpencvAngleAreaTest DnnDetectTest CameraIoTest
                  DnnSegmentTest OpencvDefectAlignTest SoakTest StatisticsReportTest SchemePackageTest
                  I18nTest SubFlowTest EditLockReleaseTest RoundAbortSummaryTest UndoHistoryAfterLoadTest NodeExceptionExitTest RejectedConnectionUndoTest DbThreadConnectionCleanupTest CameraTaskLedgerTest GlobalCameraConsumerGateTest CommDeviceGhostTest OpencvBridgeTest MeasureGreenGuardTest UiGuardsTest ScriptImageIoTest ComputeBackendTest FeatureIndexTest TrainingEvalTest ObjectCountingTest ProjectPackagerTest YoloAnnotationTest TrainingRunnerTest AnomalyDetectTest NodeExecuteSmokeTest CommBindTest
                  FactoryPasswordGuardTest FeatureMatchTest CalibChainTest OpencvNodesTest
                  ProjectPathsTest FlowCachePurgeLedgerTest ExecutionControlPolicyTest
                  AuxDialogMenuRouterTest ModuleEditorRegistryTest UITranslatorTest
                  ManualPathResolverTest RoundVariableFeedTest NodeIconPaletteTest UpstreamWalkTest
                  CalibrationBoardTest DiagnosticsCollectorTest CalibrationWizardTest DeepOcrToolTest
                  FlowExecutorOwnershipTest RoiGeometryTest FixtureValidationTest GraphDocumentTest PlanCompilerTest PlanReplayTest RoundResultPortTest Op023DiffReportTest MainWindowPlanUiTest
                  FlowRunContextTest NodeRunContextTest FlowExecutorTokenTest
                  RegisterValueParseTest NodeStateBodyTest FinsTest LatestFrameQueueTest)
    if(CMAKE_VERSION VERSION_GREATER_EQUAL 3.22)
        # path_list_prepend 由 CMake 负责插入并处理平台路径分隔符，避免在
        # ENVIRONMENT 值里嵌套分号导致列表被错误拆分。
        set_tests_properties(${VFP_TESTS} PROPERTIES
            ENVIRONMENT "QT_PLUGIN_PATH=${VFP_DEPLOY_DIR}"
            ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:${VFP_DEPLOY_DIR}")
        # ADR-20261223：测试运行环境不再注入 HALCON PATH；非 OCR 测试必须零 HALCON 通过。
    else()
        set(_vfp_test_path "${VFP_DEPLOY_DIR}")
        set_tests_properties(${VFP_TESTS} PROPERTIES
            ENVIRONMENT "QT_PLUGIN_PATH=${VFP_DEPLOY_DIR};PATH=${_vfp_test_path}")
    endif()
endif()
