#include "MainWindowModules.h"

#include "../../mpr/MprInteractionGeometry.h"
#include "../mpr/MprCanvas.h"
#include "../projection/ProjectionPreviewPage.h"
#include "../volume3d/Volume3DCanvas.h"
#include "../widgets/FluentControlsStyle.h"
#include <QCheckBox>
#include <QFrame>
#include <QHBoxLayout>
#include <QLabel>
#include <QLoggingCategory>
#include <QSplitter>
#include <QTabWidget>
#include <QToolButton>
#include <QVBoxLayout>
#include <QWidget>

#include <array>
#include <limits>
#include <utility>

namespace vg::ui {
namespace {
Q_LOGGING_CATEGORY(volume3DAdapter, "vgpromax.volume.lifecycle", QtWarningMsg)
template <typename Widget>
Widget* fluentRole(Widget* widget, const char* role) {
    widget->setProperty("vgFluentRole", QString::fromLatin1(role));
    return widget;
}

void addViewHeader(QVBoxLayout* root, const QString& title, const QString& subtitle) {
    auto* header = fluentRole(new QWidget, "command");
    header->setObjectName(QStringLiteral("viewHeader"));
    auto* headerLayout = new QHBoxLayout(header);
    headerLayout->setContentsMargins(12, 7, 12, 7);
    auto* name = fluentRole(new QLabel(title), "section");
    name->setObjectName(QStringLiteral("viewTitle"));
    auto* info = fluentRole(new QLabel(subtitle), "caption");
    info->setObjectName(QStringLiteral("viewInfo"));
    headerLayout->addWidget(name);
    headerLayout->addStretch();
    headerLayout->addWidget(info);
    root->addWidget(header);
}

QWidget* makeMprView(const QString& title, const QString& subtitle, QColor accent,
                     QVulkanInstance* instance, MprCanvas*& canvas) {
    auto* frame = fluentRole(new QFrame, "card");
    frame->setObjectName(QStringLiteral("viewFrame"));
    frame->setMinimumSize(230, 170);
    auto* root = new QVBoxLayout(frame);
    root->setContentsMargins(1, 1, 1, 1);
    root->setSpacing(0);
    addViewHeader(root, title, subtitle);
    canvas = new MprCanvas(accent, instance);
    canvas->setWheelZoomEnabled(true);
    // Let Vulkan fit the image once in the full surface. A QWidget-side fit
    // would quantize the viewport twice and cannot honor non-square spacing.
    auto* surface = QWidget::createWindowContainer(canvas, frame);
    surface->setMinimumSize(230, 140);
    root->addWidget(surface, 1);
    return frame;
}

QWidget* makeVolume3DView(const QString& title, const QString& subtitle, QVulkanInstance* instance,
                          int cudaOrdinal, MainWindowWorkspaceBundle& result) {
    auto* frame = fluentRole(new QFrame, "card");
    frame->setObjectName(QStringLiteral("viewFrame"));
    frame->setMinimumSize(230, 170);
    auto* root = new QVBoxLayout(frame);
    root->setContentsMargins(1, 1, 1, 1);
    root->setSpacing(0);
    addViewHeader(root, title, subtitle);
    auto* window = new Volume3DCanvas(instance);
    // Only pin the 3D window, before its container can expose it. The MPR
    // windows continue to use their own existing Vulkan adapter selection.
    const bool pinned = window->configureCudaDevice(cudaOrdinal);
    qCDebug(volume3DAdapter) << "3D CUDA adapter configuration" << cudaOrdinal << pinned;
    auto* surface = QWidget::createWindowContainer(window, frame);
    surface->setMinimumSize(230, 140);
    root->addWidget(surface, 1);
    result.volume3DCanvas = window;
    result.volume3DSurface = surface;
    result.volume3DUnavailable = new QLabel(frame);
    result.volume3DUnavailable->setObjectName(QStringLiteral("volume3DUnavailable"));
    result.volume3DUnavailable->setAlignment(Qt::AlignCenter);
    result.volume3DUnavailable->setWordWrap(true);
    result.volume3DUnavailable->hide();
    root->addWidget(result.volume3DUnavailable);
    return frame;
}

} // namespace

MainWindowWorkspaceBundle makeMainWindowWorkspace(QVulkanInstance* instance, int cudaOrdinal,
                                                  QStatusBar& footer) {
    using mpr::interaction::Plane;
    MainWindowWorkspaceBundle result;
    result.splitter = new QSplitter;
    result.splitter->setChildrenCollapsible(false);
    result.mpr.page = fluentRole(new QWidget, "page");
    auto* grid = new QVBoxLayout(result.mpr.page);
    grid->setContentsMargins(8, 8, 8, 8);
    grid->setSpacing(4);
    result.mpr.top = new QSplitter(Qt::Horizontal);
    result.mpr.bottom = new QSplitter(Qt::Horizontal);
    result.mpr.top->addWidget(makeMprView(QStringLiteral("XY 切片"), QStringLiteral("MPR"), mprPlaneColor(Plane::XY),
                                      instance, result.mpr.canvases[0]));
    result.mpr.top->addWidget(makeMprView(QStringLiteral("XZ 切片"), QStringLiteral("MPR"), mprPlaneColor(Plane::XZ),
                                      instance, result.mpr.canvases[1]));
    result.mpr.bottom->addWidget(makeMprView(QStringLiteral("YZ 切片"), QStringLiteral("MPR"), mprPlaneColor(Plane::YZ),
                                         instance, result.mpr.canvases[2]));
    result.mpr.canvases[0]->setDisplayPlane(MprCanvas::DisplayPlane::XY);
    result.mpr.canvases[1]->setDisplayPlane(MprCanvas::DisplayPlane::XZ);
    result.mpr.canvases[2]->setDisplayPlane(MprCanvas::DisplayPlane::YZ);
    result.mpr.bottom->addWidget(makeVolume3DView(QStringLiteral("3D 体视图"), QStringLiteral("体渲染"), instance,
                                              cudaOrdinal, result));
    grid->addWidget(result.mpr.top);
    grid->addWidget(result.mpr.bottom);

    result.dataTabs = fluentRole(new QTabWidget, "page");
    result.dataTabs->setObjectName(QStringLiteral("dataViews"));
    result.dataTabs->setAccessibleName(QStringLiteral("成像视图"));
    auto* viewCommands = new QWidget;
    auto* viewCommandRow = new QHBoxLayout(viewCommands);
    viewCommandRow->setContentsMargins(8, 3, 10, 3);
    result.mpr.layouts = new vg::ui::ParameterComboBox;
    result.mpr.layouts->setObjectName(QStringLiteral("workspaceViewLayout"));
    result.mpr.layouts->setAccessibleName(QStringLiteral("体数据视图布局"));
    result.mpr.layouts->addItems({QStringLiteral("四视图"), QStringLiteral("三视图"), QStringLiteral("双视图"), QStringLiteral("单视图")});
    auto* layoutLabel = fluentRole(new QLabel(QStringLiteral("视图布局")), "caption");
    layoutLabel->setBuddy(result.mpr.layouts);
    viewCommandRow->addWidget(layoutLabel);
    viewCommandRow->addWidget(result.mpr.layouts);
    result.mpr.reset = fluentRole(new QToolButton, "nav");
    result.mpr.reset->setObjectName(QStringLiteral("resetMprViews"));
    fluent_detail::setFontAwesomeIcon(*result.mpr.reset, QStringLiteral("sync-alt"));
    result.mpr.reset->setAccessibleName(QStringLiteral("复位全部视图"));
    result.mpr.reset->setToolTip(QStringLiteral("复位切片定位、十字线、缩放平移和灰度。重建体在体模式下同时恢复到原始重建位姿；在十字线模式下保留体位姿。"));
    result.mpr.reset->setFocusPolicy(Qt::StrongFocus);
    result.mpr.reset->setEnabled(false);
    viewCommandRow->addWidget(result.mpr.reset);
    result.mpr.showReconstructionRoi = new QCheckBox(QStringLiteral("重建 ROI"));
    result.mpr.showReconstructionRoi->setObjectName(QStringLiteral("showReconstructionRoi"));
    result.mpr.showReconstructionRoi->setToolTip(QStringLiteral("显示已重建体素网格的边界。不裁剪投影，也不改变输出尺寸。"));
    result.mpr.showReconstructionRoi->setChecked(true);
    result.mpr.showReconstructionRoi->hide();
    viewCommandRow->addWidget(result.mpr.showReconstructionRoi);
    result.dataTabs->setCornerWidget(viewCommands, Qt::TopRightCorner);
    result.dataTabs->addTab(result.mpr.page, QStringLiteral("体数据"));

    result.projectionPage = new ProjectionPreviewPage(instance, footer);
    result.dataTabs->addTab(result.projectionPage, QStringLiteral("投影预览"));
    result.splitter->addWidget(result.dataTabs);
    return result;
}

} // namespace vg::ui
