#pragma once

#include "../../app/AppProjectionInput.h"
#include "../../../Calib/include/CalibApi.h"

#include <QObject>

class CalibPage;
class QStatusBar;
class ReconPanel;
struct CalibResult;

namespace vg::ui {

class CalibrationWorkflowController final : public QObject {
public:
    CalibrationWorkflowController(CalibPage& page, ReconPanel& reconstruction, QStatusBar& footer);

    void setProjection(app::AppProjectionInput::Ptr projection);

private:
    void applyGeometry(const CalibResult& result, const CalibConfig& config);

    CalibPage& page_;
    ReconPanel& reconstruction_;
    QStatusBar& footer_;
};

} // namespace vg::ui
