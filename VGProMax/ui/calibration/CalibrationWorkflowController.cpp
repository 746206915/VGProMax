#include "CalibrationWorkflowController.h"

#include "CalibPage.h"
#include "../reconstruction/ReconPanel.h"

#include <utility>

namespace vg::ui {

CalibrationWorkflowController::CalibrationWorkflowController(CalibPage& page, ReconPanel& reconstruction)
    : page_(page), reconstruction_(reconstruction) {
    connect(&page_, &CalibPage::applyGeometryRequested, this, &CalibrationWorkflowController::applyGeometry);
}

void CalibrationWorkflowController::setProjection(app::AppProjectionInput::Ptr projection) {
    page_.setProjection(projection);
}

void CalibrationWorkflowController::applyGeometry(const CalibResult& result, const CalibConfig& config) {
    const bool applied = reconstruction_.applyCalibration(result, config);
    page_.showStatusMessage(applied ? QStringLiteral("标定几何已应用到重建参数。")
                                    : QStringLiteral("标定几何无效，未更新重建参数。"));
}

} // namespace vg::ui
