#include "CalibrationWorkflowController.h"

#include "CalibPage.h"
#include "../reconstruction/ReconPanel.h"

#include <QStatusBar>

#include <utility>

namespace vg::ui {

CalibrationWorkflowController::CalibrationWorkflowController(CalibPage& page, ReconPanel& reconstruction,
                                                             QStatusBar& footer)
    : page_(page), reconstruction_(reconstruction), footer_(footer) {
    connect(&page_, &CalibPage::applyGeometryRequested, this, &CalibrationWorkflowController::applyGeometry);
}

void CalibrationWorkflowController::setProjection(app::AppProjectionInput::Ptr projection) {
    page_.setProjection(std::move(projection));
}

void CalibrationWorkflowController::applyGeometry(const CalibResult& result, const CalibConfig& config) {
    const bool applied = reconstruction_.applyCalibration(result, config);
    footer_.showMessage(applied ? QStringLiteral("标定几何已应用到重建参数。")
                                : QStringLiteral("标定几何无效，未更新重建参数。"), 5000);
}

} // namespace vg::ui
