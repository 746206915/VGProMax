#pragma once

#include "../../app/AppProjectionInput.h"
#include "../../../Calib/include/CalibApi.h"

#include <QObject>

class CalibPage;
class ReconPanel;
struct CalibResult;

namespace vg::ui {

class CalibrationWorkflowController final : public QObject {
public:
    CalibrationWorkflowController(CalibPage& page, ReconPanel& reconstruction);

    void setProjection(app::AppProjectionInput::Ptr projection);

private:
    void applyGeometry(const CalibResult& result, const CalibConfig& config);

    CalibPage& page_;
    ReconPanel& reconstruction_;
};

} // namespace vg::ui
