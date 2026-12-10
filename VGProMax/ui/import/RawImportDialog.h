#pragma once

#include "../../app/AppVolumeLoadJob.h"

#include <QDialog>

#include <array>
#include <QString>

class QComboBox;
class QDoubleSpinBox;
class QFormLayout;
class QLabel;
class QLineEdit;
class QScrollArea;
class QSpinBox;

class RawImportDialog final : public QDialog {
public:
    explicit RawImportDialog(QWidget* parent = nullptr, const QString& initialPath = {}, int initialKind = 0);

    bool isProjection() const;
    vg::app::AppVolumeLoadJob::Request loadRequest() const;
    // The reconstruction panel's synchronous bright-field reader. Stack
    // imports use loadRequest() instead.
    bool loadData(RawVolumeData* output, QString* errorMessage) const;

protected:
    void accept() override;

private:
    void chooseFile();
    void updateFormatInputs();
    void updateFilenameDimensions();

    QLineEdit* path_ = nullptr;
    QScrollArea* scroll_ = nullptr;
    QWidget* rawLayoutCard_ = nullptr;
    QWidget* spacingCard_ = nullptr;
    QFormLayout* spacingForm_ = nullptr;
    QComboBox* kind_ = nullptr;
    QComboBox* scalarType_ = nullptr;
    QComboBox* byteOrder_ = nullptr;
    QSpinBox* width_ = nullptr;
    QSpinBox* height_ = nullptr;
    QSpinBox* depth_ = nullptr;
    QSpinBox* headerOffset_ = nullptr;
    QSpinBox* frameOffset_ = nullptr;
    bool unsupportedInteger32Hint_ = false;
    std::array<QDoubleSpinBox*, 3> volumeSpacing_{};
    std::array<QDoubleSpinBox*, 2> tiffProjectionSpacing_{};
    QLabel* filenameHint_ = nullptr;
    QLabel* inputError_ = nullptr;
    QLabel* depthLabel_ = nullptr;
    QString lastInferredPath_;
};
