#include "ReconPanel.h"
#include "../widgets/WheelNeutralEditors.h"

#include <QAbstractSpinBox>
#include <QComboBox>
#include <QCheckBox>
#include <QDialog>
#include <QDialogButtonBox>
#include <QDoubleSpinBox>
#include <QFileDialog>
#include <QFileInfo>
#include <QFile>
#include <QFormLayout>
#include <QFrame>
#include <QGridLayout>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QProgressBar>
#include <QStackedWidget>
#include <QPushButton>
#include <QSaveFile>
#include <QMessageBox>
#include <QScrollArea>
#include <QSpinBox>
#include <QStyle>
#include <QTabBar>
#include <QTabWidget>
#include <QVBoxLayout>

#include <nlohmann/json.hpp>

#include <algorithm>
#include <cmath>
#include <functional>
#include <limits>
#include <numbers>
#include <utility>
#include <vector>

namespace {

constexpr int projectionDimensionMax = (std::numeric_limits<int>::max)();
constexpr double outputOffsetLimitMm = 100000;
constexpr double outputRotationLimitDegrees = 360;

template <typename Widget>
Widget* role(Widget* widget, const char* name) {
    widget->setProperty("vgFluentRole", QString::fromLatin1(name));
    return widget;
}

QLabel* heading(QWidget* parent, const QString& text, const char* name) {
    auto* label = role(new QLabel(text, parent), name);
    label->setWordWrap(true);
    return label;
}

QFormLayout* formCard(QFrame*& card, QWidget* parent, const QString& title) {
    card = role(new QFrame(parent), "card");
    auto* body = new QVBoxLayout(card);
    body->setContentsMargins(4, 4, 4, 4);
    body->setSpacing(8);
    body->addWidget(heading(card, title, "section"));
    auto* form = new QFormLayout;
    form->setContentsMargins(0, 0, 0, 0);
    form->setLabelAlignment(Qt::AlignLeft | Qt::AlignVCenter);
    form->setFieldGrowthPolicy(QFormLayout::AllNonFixedFieldsGrow);
    form->setRowWrapPolicy(QFormLayout::WrapLongRows);
    form->setHorizontalSpacing(12);
    form->setVerticalSpacing(8);
    body->addLayout(form);
    return form;
}

QDoubleSpinBox* makeDouble(double min, double max, int decimals, double value, QWidget* parent) {
    auto* box = new vg::ui::ParameterDoubleSpinBox(parent);
    box->setDecimals(decimals);
    box->setRange(min, max);
    box->setValue(value);
    box->setKeyboardTracking(false);
    return box;
}

QSpinBox* makeInteger(int min, int max, int value, QWidget* parent) {
    auto* box = new vg::ui::ParameterSpinBox(parent);
    box->setRange(min, max);
    box->setValue(value);
    box->setKeyboardTracking(false);
    return box;
}

QLabel* projectionSizeLabel(QWidget* parent, const char* name, const QString& caption, unsigned int count) {
    auto* label = new QLabel(count ? QString::number(count) : QStringLiteral("尚未加载投影"), parent);
    label->setObjectName(QString::fromLatin1(name));
    label->setAccessibleName(QStringLiteral("%1：%2").arg(caption, label->text()));
    return label;
}

bool axisPointsTowardNominalZ(const ReconParam& p) {
    // Matches FDKRecon Geometry: unit(euler({0,0,1}, ax, ay, 0)).z > 1e-4.
    const double ax = p.AxisRotateX * std::numbers::pi / 180.0;
    const double ay = p.AxisRotateY * std::numbers::pi / 180.0;
    const double cosX = std::cos(ax);
    const double x = cosX * std::sin(ay);
    const double y = -std::sin(ax);
    const double z = cosX * std::cos(ay);
    return z * (1.0 / std::sqrt(x*x + y*y + z*z)) > 1e-4;
}

bool validCalibrationGeometry(const CalibResult& result) noexcept {
    return std::isfinite(result.SDD) && std::isfinite(result.SOD) &&
        std::isfinite(result.DetectorOffsetH) && std::isfinite(result.DetectorOffsetV) &&
        std::isfinite(result.AxisRotateX) && std::isfinite(result.AxisRotateY) &&
        std::isfinite(result.AxisOffsetH) && result.SDD > result.SOD && result.SOD > 0.0;
}

QString actualName(ReconBackend backend) {
    switch (backend) {
    case RECON_BACKEND_CUDA: return QStringLiteral("CUDA");
    case RECON_BACKEND_CPU: return QStringLiteral("CPU");
    case RECON_BACKEND_VULKAN_COMPUTE: return QStringLiteral("Vulkan Compute");
    default: return {};
    }
}

QString backendReasonText(const QString& reason) {
    if (reason == QStringLiteral("调试覆盖：显式选择 CPU")) return QStringLiteral("调试指定CPU");
    // Localize explicit upstream no-device diagnoses only. A missing build,
    // driver failure, or unavailable ordinal must not be called "no device".
    const auto folded = reason.toCaseFolded();
    if (folded.contains(QStringLiteral("no cuda-capable device")) ||
        folded.contains(QStringLiteral("(devices=0)")) ||
        folded.contains(QStringLiteral("cudaerrornodevice")))
        return QStringLiteral("未检测到支持 CUDA 的设备");
    return reason;
}

bool readJsonNumber(const nlohmann::json& object, const char* key, double& value) {
    const auto found = object.find(key);
    if (found == object.end() || !found->is_number()) return false;
    try {
        value = found->get<double>();
    } catch (const nlohmann::json::exception&) {
        return false;
    }
    return std::isfinite(value);
}

bool readJsonUnsigned(const nlohmann::json& object, const char* key, std::uint64_t& value) {
    const auto found = object.find(key);
    if (found == object.end() || !found->is_number_integer()) return false;
    try {
        if (found->is_number_unsigned()) {
            value = found->get<std::uint64_t>();
            return true;
        }
        const auto signedValue = found->get<std::int64_t>();
        if (signedValue < 0) return false;
        value = static_cast<std::uint64_t>(signedValue);
        return true;
    } catch (const nlohmann::json::exception&) {
        return false;
    }
}

template <std::size_t N>
bool readJsonFiniteArray(const nlohmann::json& value, std::array<double, N>& output) {
    if (!value.is_array() || value.size() != output.size()) return false;
    for (std::size_t index = 0; index < output.size(); ++index) {
        if (!value[index].is_number()) return false;
        try {
            output[index] = value[index].get<double>();
        } catch (const nlohmann::json::exception&) {
            return false;
        }
        if (!std::isfinite(output[index])) return false;
    }
    return true;
}

bool readJsonUnsignedArray(const nlohmann::json& value, std::array<unsigned int, 3>& output) {
    if (!value.is_array() || value.size() != output.size()) return false;
    for (std::size_t index = 0; index < output.size(); ++index) {
        if (!value[index].is_number_integer()) return false;
        std::uint64_t number = 0;
        try {
            if (value[index].is_number_unsigned()) number = value[index].get<std::uint64_t>();
            else {
                const auto signedNumber = value[index].get<std::int64_t>();
                if (signedNumber < 0) return false;
                number = static_cast<std::uint64_t>(signedNumber);
            }
        } catch (const nlohmann::json::exception&) {
            return false;
        }
        if (number > std::numeric_limits<unsigned int>::max()) return false;
        output[index] = static_cast<unsigned int>(number);
    }
    return true;
}

bool readJsonInt(const nlohmann::json& object, const char* key, int& value) {
    const auto found = object.find(key);
    if (found == object.end() || !found->is_number_integer()) return false;
    try {
        if (found->is_number_unsigned()) {
            const auto number = found->get<std::uint64_t>();
            if (number > static_cast<std::uint64_t>(std::numeric_limits<int>::max())) return false;
            value = static_cast<int>(number);
            return true;
        }
        const auto number = found->get<std::int64_t>();
        if (number < std::numeric_limits<int>::min() || number > std::numeric_limits<int>::max()) return false;
        value = static_cast<int>(number);
        return true;
    } catch (const nlohmann::json::exception&) {
        return false;
    }
}

} // namespace

class ReconPanel::ParametersDialog final : public QDialog {
public:
    explicit ParametersDialog(ReconPanel& panel) : QDialog(&panel), panel_(panel), draft_(panel.values_) {
        setObjectName(QStringLiteral("reconParametersDialog"));
        setProperty("vgFluentForm", true);
        role(this, "shell");
        setWindowTitle(QStringLiteral("重建参数…"));
        resize(800, 590);
        auto* root = new QVBoxLayout(this);
        root->setContentsMargins(16, 16, 16, 16);
        root->setSpacing(16);
        auto* header = new QVBoxLayout;
        header->setSpacing(4);
        header->addWidget(heading(this, QStringLiteral("重建参数"), "title"));
        root->addLayout(header);
        auto* tabs = tabs_ = role(new QTabWidget(this), "nav");
        tabs->setObjectName(QStringLiteral("reconParameterGroups"));
        tabs->setDocumentMode(true);
        tabs->setUsesScrollButtons(true);
        tabs->setElideMode(Qt::ElideNone);
        tabs->tabBar()->setExpanding(false);
        role(tabs->tabBar(), "nav");
        root->addWidget(tabs, 1);
        const auto page = [tabs](const QString& title) {
            auto* scroll = new QScrollArea(tabs);
            scroll->setFrameShape(QFrame::NoFrame);
            scroll->setWidgetResizable(true);
            auto* content = role(new QWidget, "page");
            scroll->setWidget(content);
            tabs->addTab(scroll, title);
            tabs->setTabToolTip(tabs->count() - 1, title);
            return content;
        };
        buildGeometry(page(QStringLiteral("探测器与扫描几何")));
        buildBrightField(page(QStringLiteral("校正")));
        buildOutput(page(QStringLiteral("输出体")));
        buildReconstruction(page(QStringLiteral("重建方式")));
        auto* footer = role(new QFrame(this), "footer");
        auto* footerLayout = new QVBoxLayout(footer);
        footerLayout->setContentsMargins(0, 8, 0, 0);
        footerLayout->setSpacing(8);
        error_ = role(new QLabel(footer), "caption");
        error_->setObjectName(QStringLiteral("reconParametersError"));
        error_->setTextFormat(Qt::PlainText);
        error_->setWordWrap(true);
        error_->hide();
        footerLayout->addWidget(error_);
        auto* buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, footer);
        buttons->layout()->setContentsMargins(0, 0, 0, 0);
        buttons->layout()->setSpacing(8);
        buttons->button(QDialogButtonBox::Ok)->setText(QStringLiteral("确定"));
        buttons->button(QDialogButtonBox::Cancel)->setText(QStringLiteral("取消"));
        buttons->button(QDialogButtonBox::Ok)->setObjectName(QStringLiteral("acceptReconParameters"));
        buttons->button(QDialogButtonBox::Ok)->setProperty("vgPrimaryAction", true);
        buttons->button(QDialogButtonBox::Ok)->setDefault(true);
        buttons->button(QDialogButtonBox::Cancel)->setObjectName(QStringLiteral("cancelReconParameters"));
        footerLayout->addWidget(buttons);
        root->addWidget(footer);
        connect(buttons, &QDialogButtonBox::accepted, this, &ParametersDialog::accept);
        connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::reject);
    }

    bool validated() const noexcept { return validated_; }
    ParameterValues takeDraft() { return std::move(draft_); }

    void accept() override {
        if (panel_.isRunning() || !panel_.isEnabled()) return;
        QAbstractSpinBox* first = nullptr;
        QString firstError;
        for (auto* spin : spins_) {
            const auto error = vg::ui::numberInputError(*spin);
            if (!first && !error.isEmpty()) { first = spin; firstError = error; }
        }
        if (first) {
            for (int i = 0; i < tabs_->count(); ++i) {
                if (tabs_->widget(i)->isAncestorOf(first)) { tabs_->setCurrentIndex(i); break; }
            }
            showError(firstError);
            if (auto* scroll = qobject_cast<QScrollArea*>(tabs_->currentWidget())) scroll->ensureWidgetVisible(first);
            first->setFocus(Qt::OtherFocusReason);
            return;
        }
        for (auto* spin : spins_) if (spin->isEnabled()) spin->interpretText();
        for (const auto& read : reads_) read();
        const auto path = brightPath_->text().trimmed();
        if (path.isEmpty()) draft_.brightField = {};
        else draft_.brightField.path = QFileInfo(path).absoluteFilePath();
        const auto error = panel_.parametersError(draft_);
        if (!error.isEmpty()) {
            showError(error);
            return;
        }
        const auto& committed = panel_.values_;
        if (panel_.previewOutputPose_ && (draft_.pose != committed.pose ||
            draft_.axisOffsetH != committed.axisOffsetH || draft_.axisRotateX != committed.axisRotateX ||
            draft_.axisRotateY != committed.axisRotateY)) {
            QString previewError;
            if (!panel_.previewOutputPose_(draft_.snapshot().parameters, previewError)) {
                showError(previewError);
                return;
            }
        }
        validated_ = true;
        QDialog::accept();
    }

private:
    void showError(const QString& error) {
        error_->setText(error);
        error_->show();
    }

    template<class Integer>
    QSpinBox* integer(QWidget* parent, const char* name, int min, int max, Integer& value) {
        auto* box = makeInteger(min, max, static_cast<int>(value), parent);
        box->setObjectName(QString::fromLatin1(name));
        spins_.push_back(box);
        reads_.push_back([box, &value] { value = static_cast<Integer>(box->value()); });
        return box;
    }

    QDoubleSpinBox* real(QWidget* parent, const char* name, double min, double max, int decimals, double& value) {
        auto* box = makeDouble(min, max, decimals, value, parent);
        box->setObjectName(QString::fromLatin1(name));
        spins_.push_back(box);
        reads_.push_back([box, &value] { value = box->value(); });
        return box;
    }

    QDoubleSpinBox* outputPoseField(QWidget* parent, const char* name, double limit,
                                   double& draft, const double& live) {
        auto* box = makeDouble(-limit, limit, 4, draft, parent);
        box->setObjectName(QString::fromLatin1(name));
        spins_.push_back(box);
        reads_.push_back([box, opened = box->value(), &draft, &live] {
            draft = box->value() == opened ? live : box->value();
        });
        return box;
    }

    void buildGeometry(QWidget* page) {
        auto* columns = new QGridLayout(page);
        columns->setContentsMargins(16, 16, 16, 16);
        columns->setHorizontalSpacing(24);
        columns->setVerticalSpacing(16);
        QFrame* detector = nullptr;
        auto* detectorForm = formCard(detector, page, QStringLiteral("探测器"));
        QFrame* scan = nullptr;
        auto* scanForm = formCard(scan, page, QStringLiteral("扫描与转轴"));
        columns->addWidget(detector, 0, 0, Qt::AlignTop);
        columns->addWidget(scan, 0, 1, Qt::AlignTop);
        columns->setColumnStretch(0, 1);
        columns->setColumnStretch(1, 1);
        const QString mm = QStringLiteral("mm");
        const QString deg = QStringLiteral("°");
        const auto addLoadedSize = [detector, detectorForm](const QString& label, const char* name, unsigned int count) {
            detectorForm->addRow(label, projectionSizeLabel(detector, name, label, count));
        };
        const auto addFullSize = [this, detector, detectorForm, &addLoadedSize](const QString& label, const char* name, unsigned int& count) {
            // Preserve unsupported imported values for inspection rather than narrowing/clamping them in a spin box.
            if (count > static_cast<unsigned int>(projectionDimensionMax)) addLoadedSize(label, name, count);
            else vg::ui::addNumberRow(*detectorForm, label, integer(detector, name, 0, projectionDimensionMax, count), QStringLiteral("px"));
        };
        addLoadedSize(QStringLiteral("投影宽度（像素）"), "reconParamImageWidth", panel_.loadedProjectionDimensions_[0]);
        addLoadedSize(QStringLiteral("投影高度（像素）"), "reconParamImageHeight", panel_.loadedProjectionDimensions_[1]);
        addFullSize(QStringLiteral("全幅宽度"), "reconParamImageFullWidth", draft_.projection[2]);
        addFullSize(QStringLiteral("全幅高度"), "reconParamImageFullHeight", draft_.projection[3]);
        addLoadedSize(QStringLiteral("投影帧数"), "reconParamImageQuantity", panel_.loadedProjectionDimensions_[2]);
        vg::ui::addNumberRow(*detectorForm, QStringLiteral("列像元间距（PxSize）"), real(detector, "reconParamPxSize", 0, 10000, 6, draft_.px), mm);
        vg::ui::addNumberRow(*detectorForm, QStringLiteral("行像元间距（PySize）"), real(detector, "reconParamPySize", 0, 10000, 6, draft_.py), mm);
        vg::ui::addNumberRow(*detectorForm, QStringLiteral("探测器水平偏移"), real(detector, "reconParamDetectorOffsetH", -100000, 100000, 6, draft_.detectorOffsetH), mm);
        vg::ui::addNumberRow(*detectorForm, QStringLiteral("探测器垂直偏移"), real(detector, "reconParamDetectorOffsetV", -100000, 100000, 6, draft_.detectorOffsetV), mm);
        vg::ui::addNumberRow(*scanForm, QStringLiteral("源到探测器（SDD）"), real(scan, "reconParamSDD", 0, 1000000, 6, draft_.sdd), mm);
        vg::ui::addNumberRow(*scanForm, QStringLiteral("源到转轴参考中心（SOD）"), real(scan, "reconParamSOD", 0, 1000000, 6, draft_.sod), mm);
        vg::ui::addNumberRow(*scanForm, QStringLiteral("起始角"), real(scan, "reconParamStartAngle", -100000, 100000, 6, draft_.startAngle), deg);
        vg::ui::addNumberRow(*scanForm, QStringLiteral("角度范围"), real(scan, "reconParamAngleExtent", 0, 100000, 6, draft_.angleExtent), deg);
        parker_ = new vg::ui::ParameterComboBox(scan);
        parker_->setObjectName(QStringLiteral("reconParamEnableParkerWeighting"));
        parker_->addItem(QStringLiteral("关闭"), RECON_PARKER_OFF);
        parker_->addItem(QStringLiteral("频率分离 Parker（低噪推荐）"), RECON_PARKER_FREQUENCY_SPLIT);
        parker_->addItem(QStringLiteral("标准 Parker"), RECON_PARKER_STANDARD);
        parker_->setCurrentIndex(parker_->findData(draft_.parkerMode));
        parker_->setToolTip(QStringLiteral("仅对短扫描（角度范围 < 360° 且 ≥ 180° + 2×最大扇角）生效。“频率分离 Parker”仅在低频施加短扫补偿以消除暗阴影与亮度漂移，高频保持全帧等权平均以不放大颗粒噪点。"));
        reads_.push_back([this] {
            draft_.parkerMode = parker_->currentData().toInt();
            draft_.parkerWeighting = draft_.parkerMode != RECON_PARKER_OFF;
        });
        scanForm->addRow(QStringLiteral("短扫冗余加权"), parker_);
        auto* direction = new vg::ui::ParameterComboBox(scan);
        direction->setObjectName(QStringLiteral("reconParamRotateDirection"));
        direction->addItem(QStringLiteral("顺时针"), 0);
        direction->addItem(QStringLiteral("逆时针"), 1);
        direction->setCurrentIndex(direction->findData(draft_.direction));
        reads_.push_back([this, direction] { draft_.direction = direction->currentData().toInt(); });
        scanForm->addRow(QStringLiteral("旋转方向"), direction);
        vg::ui::addNumberRow(*scanForm, QStringLiteral("转轴 X 倾角"), real(scan, "reconParamAxisRotateX", -180, 180, 6, draft_.axisRotateX), deg);
        vg::ui::addNumberRow(*scanForm, QStringLiteral("转轴 Y 倾角"), real(scan, "reconParamAxisRotateY", -180, 180, 6, draft_.axisRotateY), deg);
        vg::ui::addNumberRow(*scanForm, QStringLiteral("转轴水平偏移"), real(scan, "reconParamAxisOffsetH", -100000, 100000, 6, draft_.axisOffsetH), mm);
        columns->setRowStretch(1, 1);
    }

    void buildBrightField(QWidget* page) {
        auto* body = new QVBoxLayout(page);
        body->setContentsMargins(16, 16, 16, 16);
        body->setSpacing(16);
        QFrame* file = nullptr;
        auto* form = formCard(file, page, QStringLiteral("明场校正"));
        auto* how = heading(file, QStringLiteral("留空使用默认明场（I₀ = 65535）。可选与投影同尺寸的单帧 UInt16 RAW 或 TIFF。"), "caption");
        form->addRow(how);
        auto* pathRow = new QWidget(file);
        auto* pathLayout = new QHBoxLayout(pathRow);
        pathLayout->setContentsMargins(0, 0, 0, 0);
        pathLayout->setSpacing(8);
        brightPath_ = new QLineEdit(draft_.brightField.path, pathRow);
        brightPath_->setObjectName(QStringLiteral("reconBrightFieldPath"));
        brightPath_->setAccessibleName(QStringLiteral("明场文件路径（可选）"));
        brightPath_->setPlaceholderText(QStringLiteral("未选择，使用默认明场"));
        auto* browse = role(new QPushButton(QStringLiteral("浏览…"), pathRow), "command");
        browse->setObjectName(QStringLiteral("browseReconBrightField"));
        vg::ui::fluent_detail::setLineIcon(*browse, QStringLiteral("folder-open"));
        browse->setIconSize(QSize(18, 18));
        browse->setAccessibleName(QStringLiteral("浏览明场文件"));
        browse->setToolTip(QStringLiteral("浏览明场文件"));
        browse->setAutoDefault(false);
        auto* clear = new QPushButton(QStringLiteral("清除"), pathRow);
        clear->setObjectName(QStringLiteral("clearReconBrightField"));
        clear->setAccessibleName(QStringLiteral("清除明场文件"));
        vg::ui::fluent_detail::setLineIcon(*clear, QStringLiteral("times-circle"));
        clear->setIconSize(QSize(18, 18));
        clear->setToolTip(QStringLiteral("清除明场文件"));
        browse->setText({});
        clear->setText({});
        clear->setAutoDefault(false);
        pathLayout->addWidget(brightPath_, 1);
        pathLayout->addWidget(browse);
        pathLayout->addWidget(clear);
        auto* pathLabel = new QLabel(QStringLiteral("明场文件（可选）"), file);
        pathLabel->setBuddy(brightPath_);
        form->addRow(pathLabel, pathRow);
        body->addWidget(file);
        QFrame* raw = nullptr;
        auto* rawForm = formCard(raw, page, QStringLiteral("RAW 文件布局"));
        const auto addProjectionSize = [&](const QString& label, const char* name, unsigned int pixels) {
            rawForm->addRow(label, projectionSizeLabel(raw, name, label, pixels));
        };
        addProjectionSize(QStringLiteral("宽度（像素）"), "reconBrightFieldWidth", panel_.loadedProjectionDimensions_[0]);
        addProjectionSize(QStringLiteral("高度（像素）"), "reconBrightFieldHeight", panel_.loadedProjectionDimensions_[1]);
        vg::ui::addNumberRow(*rawForm, QStringLiteral("文件头偏移"),
                             integer(raw, "reconBrightFieldHeader", 0, (std::numeric_limits<int>::max)(), draft_.brightField.headerOffset),
                             QStringLiteral("B"));
        auto* endian = new vg::ui::ParameterComboBox(raw);
        endian->setObjectName(QStringLiteral("reconBrightFieldEndian"));
        endian->addItem(QStringLiteral("小端序"), false);
        endian->addItem(QStringLiteral("大端序"), true);
        endian->setCurrentIndex(endian->findData(draft_.brightField.sourceBigEndian));
        reads_.push_back([this, endian] { draft_.brightField.sourceBigEndian = endian->currentData().toBool(); });
        rawForm->addRow(QStringLiteral("字节序"), endian);
        body->addWidget(raw);

        QFrame* filter = nullptr;
        auto* filterForm = formCard(filter, page, QStringLiteral("FDK 滤波器"));
        filterType_ = new vg::ui::ParameterComboBox(filter);
        filterType_->setObjectName(QStringLiteral("reconParamFilterType"));
        filterType_->addItem(QStringLiteral("Ramp（RTK / Kak-Slaney）"), RECON_FILTER_RAMP);
        filterType_->addItem(QStringLiteral("Hann Ram-Lak"), RECON_FILTER_HANN_RAM_LAK);
        filterType_->addItem(QStringLiteral("Hann Ram-Lak（几何尺度）"), RECON_FILTER_HANN_RAM_LAK_GEOMETRIC_SCALE);
        filterType_->addItem(QStringLiteral("Cosine（几何尺度）"), RECON_FILTER_COSINE_GEOMETRIC_SCALE);
        filterType_->addItem(QStringLiteral("Hamming（几何尺度）"), RECON_FILTER_HAMMING_GEOMETRIC_SCALE);
        const ReconFilterType selectedFilter = draft_.filterType == RECON_FILTER_HANN_RAM_LAK_LEGACY
            ? RECON_FILTER_HANN_RAM_LAK_GEOMETRIC_SCALE : draft_.filterType;
        filterType_->setCurrentIndex(filterType_->findData(static_cast<int>(selectedFilter)));
        reads_.push_back([this] {
            draft_.filterType = static_cast<ReconFilterType>(filterType_->currentData().toInt());
        });
        filterForm->addRow(QStringLiteral("滤波方式"), filterType_);
        auto* cutoffBox = real(filter, "reconParamFilterCutoff", 0.05, 1.0, 2, draft_.filterCutoff);
        cutoffBox->setSingleStep(0.05);
        cutoffBox->setToolTip(QStringLiteral("归一化 Nyquist 截止频率（0.05–1.00）。默认 1.00；降至 0.75–0.85 可明显压制水平高频颗粒噪点并保持金属边界清晰。"));
        filterForm->addRow(QStringLiteral("滤波截止频率"), cutoffBox);
        auto* vSmoothBox = real(filter, "reconParamVerticalSmoothing", 0.0, 0.25, 3, draft_.verticalSmoothing);
        vSmoothBox->setSingleStep(0.05);
        vSmoothBox->setToolTip(QStringLiteral("投影域沿探测器垂直（v）方向的 3 点抗混叠平滑侧权重 w（核 [w, 1-2w, w]）。0 为关闭；推荐 0.15（[0.15, 0.70, 0.15]）用于抑制单层轴向噪点。"));
        filterForm->addRow(QStringLiteral("垂直抗混叠平滑"), vSmoothBox);
        auto* subvoxelBox = new QCheckBox(QStringLiteral("启用体素内 4 点超采样（摆正重建降噪）"), filter);
        subvoxelBox->setObjectName(QStringLiteral("reconParamSubvoxelSupersampling"));
        subvoxelBox->setChecked(draft_.subvoxelSupersampling);
        subvoxelBox->setToolTip(QStringLiteral("在单个体素内部（±0.25 体素正则四面体 4 点，不跨层）做各向同性亚像素反投影平均，显著抑制摆正重建时的单层高频颗粒噪点，同时保持极片与金属边缘锐度。"));
        reads_.push_back([this, subvoxelBox] { draft_.subvoxelSupersampling = subvoxelBox->isChecked(); });
        filterForm->addRow(QStringLiteral("反投影亚体素抗混叠"), subvoxelBox);
        body->addWidget(filter);
        const std::array forms{form, rawForm, filterForm};
        int labelColumnWidth = 0;
        for (auto* group : forms) {
            for (int row = 0; row < group->rowCount(); ++row) {
                if (auto* item = group->itemAt(row, QFormLayout::LabelRole))
                    labelColumnWidth = std::max(labelColumnWidth, item->sizeHint().width());
            }
        }
        for (auto* group : forms) {
            for (int row = 0; row < group->rowCount(); ++row) {
                if (auto* item = group->itemAt(row, QFormLayout::LabelRole))
                    if (auto* label = item->widget()) label->setMinimumWidth(labelColumnWidth);
            }
        }
        body->addStretch();
        const auto updatePathState = [this, raw, clear] {
            BrightFieldInput input;
            input.path = brightPath_->text().trimmed();
            raw->setEnabled(!input.path.isEmpty() && !input.isTiff());
            clear->setEnabled(!brightPath_->text().isEmpty());
        };
        connect(brightPath_, &QLineEdit::textChanged, this, updatePathState);
        connect(clear, &QPushButton::clicked, brightPath_, &QLineEdit::clear);
        updatePathState();
        connect(browse, &QPushButton::clicked, this, [this] {
            const QPointer<ParametersDialog> guard(this);
            const auto picked = QFileDialog::getOpenFileName(this, QStringLiteral("选择明场文件"), brightPath_->text(),
                QStringLiteral("RAW / TIFF (*.raw *.tif *.tiff);;所有文件 (*.*)"));
            if (guard && !picked.isEmpty()) brightPath_->setText(picked);
        });
    }

    void buildOutput(QWidget* page) {
        auto* layout = new QVBoxLayout(page);
        layout->setContentsMargins(16, 16, 16, 16);
        layout->setSpacing(16);
        auto* card = role(new QFrame(page), "card");
        auto* body = new QVBoxLayout(card);
        body->setContentsMargins(4, 4, 4, 4);
        body->setSpacing(12);
        body->addWidget(heading(card, QStringLiteral("输出体网格"), "section"));
        body->addWidget(heading(card, QStringLiteral("重建体模式同步中心偏移和旋转。确定仅移动当前预览；下次开始重建时按新网格采样。体素数、间距和类型只在重建时生效。"), "caption"));
        auto* grid = new QGridLayout;
        grid->setContentsMargins(0, 0, 0, 0);
        grid->setHorizontalSpacing(12);
        grid->setVerticalSpacing(8);
        const std::array<const char*, 3> countNames{"reconParamCountX", "reconParamCountY", "reconParamCountZ"};
        const std::array<const char*, 3> spacingNames{"reconParamSpacingX", "reconParamSpacingY", "reconParamSpacingZ"};
        const std::array<const char*, 3> offsetNames{"reconParamOffsetX", "reconParamOffsetY", "reconParamOffsetZ"};
        const std::array<const char*, 3> rotationNames{"reconParamRotationX", "reconParamRotationY", "reconParamRotationZ"};
        const std::array<QString, 4> labels{QStringLiteral("体素数"), QStringLiteral("体素间距"), QStringLiteral("中心偏移"), QStringLiteral("网格旋转")};
        const std::array<QString, 4> units{QString(), QStringLiteral("mm"), QStringLiteral("mm"), QStringLiteral("°")};
        for (int row = 0; row < 4; ++row) {
            auto* title = new QLabel(labels[row], page);
            grid->addWidget(title, row + 1, 0);
            if (!units[row].isEmpty()) grid->addWidget(vg::ui::inputUnitLabel(units[row], page), row + 1, 4);
        }
        for (int axis = 0; axis < 3; ++axis) {
            grid->setColumnStretch(axis + 1, 1);
            const auto name = QStringLiteral("XYZ").mid(axis, 1);
            grid->addWidget(new QLabel(name, page), 0, axis + 1, Qt::AlignCenter);
            // Keep non-positive input in the draft so validation can reject it, not snap it to a positive minimum.
            auto* spacing = real(page, spacingNames[axis], -1000, 1000, 8, draft_.spacing[axis]);
            spacing->setSingleStep(0.0001);
            const std::array<QAbstractSpinBox*, 4> boxes{
                integer(page, countNames[axis], 1, 16384, draft_.counts[axis]),
                spacing,
                outputPoseField(page, offsetNames[axis], outputOffsetLimitMm, draft_.pose.offsetMm[axis],
                                panel_.values_.pose.offsetMm[axis]),
                outputPoseField(page, rotationNames[axis], outputRotationLimitDegrees, draft_.pose.rotationDegrees[axis],
                                panel_.values_.pose.rotationDegrees[axis])};
            boxes[2]->setToolTip(QStringLiteral("沿名义世界轴，相对扫描转轴参考中心的偏移（mm）。"));
            boxes[3]->setToolTip(QStringLiteral("在扫描轴倾斜之后，绕体心按固定名义世界 X → Y → Z 轴旋转（右手角度）。"));
            for (int row = 0; row < 4; ++row) {
                boxes[row]->setAccessibleName(units[row].isEmpty() ? QStringLiteral("%1 %2").arg(name, labels[row])
                    : QStringLiteral("%1 %2（%3）").arg(name, labels[row], units[row]));
                grid->addWidget(boxes[row], row + 1, axis + 1);
            }
        }
        body->addLayout(grid);
        auto* form = new QFormLayout;
        form->setContentsMargins(0, 0, 0, 0);
        form->setLabelAlignment(Qt::AlignLeft | Qt::AlignVCenter);
        form->setFieldGrowthPolicy(QFormLayout::AllNonFixedFieldsGrow);
        form->setHorizontalSpacing(12);
        form->setVerticalSpacing(8);
        auto* type = new vg::ui::ParameterComboBox(page);
        type->setObjectName(QStringLiteral("reconParamDataType"));
        type->addItem(QStringLiteral("Float32"), RECON_DATA_FLOAT32);
        type->addItem(QStringLiteral("UInt16 · 自动灰度窗"), RECON_DATA_UINT16);
        type->setCurrentIndex(type->findData(draft_.dataType));
        reads_.push_back([this, type] { draft_.dataType = type->currentData().toInt(); });
        auto* typeLabel = new QLabel(QStringLiteral("输出数据类型"), card);
        typeLabel->setBuddy(type);
        grid->setColumnMinimumWidth(0, typeLabel->sizeHint().width());
        form->addRow(typeLabel, type);
        body->addLayout(form);
        layout->addWidget(card);
        layout->addStretch();
    }

    void buildReconstruction(QWidget* page) {
        auto* body = new QVBoxLayout(page);
        body->setContentsMargins(16, 16, 16, 16);
        body->setSpacing(16);
        QFrame* backendCard = nullptr;
        auto* backendForm = formCard(backendCard, page, QStringLiteral("重建后端"));
        auto* backend = new vg::ui::ParameterComboBox(backendCard);
        backend->setObjectName(QStringLiteral("reconParamBackend"));
        for (const auto selection : {BackendSelection::ForceCuda, BackendSelection::ForceVulkanCompute,
                                     BackendSelection::ForceCpu}) {
            const auto label = QStringLiteral("强制 %1").arg(actualName(static_cast<ReconBackend>(selection)));
            backend->addItem(label, static_cast<int>(selection));
        }
        backend->setCurrentIndex(backend->findData(static_cast<int>(draft_.backend)));
        reads_.push_back([this, backend] { draft_.backend = static_cast<BackendSelection>(backend->currentData().toInt()); });
        backendForm->addRow(QStringLiteral("后端"), backend);
        backendForm->addRow(heading(backendCard, QStringLiteral("默认使用 CUDA。后端不可用时会报告错误，可切换后端再试。"), "caption"));
        body->addWidget(backendCard);
        body->addStretch();
    }

    ReconPanel& panel_;
    ParameterValues draft_;
    QTabWidget* tabs_ = nullptr;
    QComboBox* parker_ = nullptr;
    QComboBox* filterType_ = nullptr;
    QLineEdit* brightPath_ = nullptr;
    QLabel* error_ = nullptr;
    bool validated_ = false;
    std::vector<QAbstractSpinBox*> spins_;
    std::vector<std::function<void()>> reads_;
};

ReconPanel::ReconPanel(QWidget* parent) : QWidget(parent) {
    setProperty("vgFluentForm", true);
    role(this, "page");
    auto* root = new QVBoxLayout(this);
    root->setContentsMargins(0, 0, 0, 0);
    root->setSpacing(16);
    auto* parameterActions = new QHBoxLayout;
    parameterActions->setSpacing(8);
    parametersButton_ = role(new QPushButton(QStringLiteral("重建参数…"), this), "command");
    parametersButton_->setObjectName(QStringLiteral("openReconParameters"));
    vg::ui::fluent_detail::setLineIcon(*parametersButton_, QStringLiteral("sliders-h"));
    parametersButton_->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    importParametersButton_ = new QPushButton(QStringLiteral("导入"), this);
    importParametersButton_->setObjectName(QStringLiteral("importReconParametersJson"));
    importParametersButton_->setProperty("vgFluentRole", QStringLiteral("command"));
    importParametersButton_->setToolTip(QStringLiteral("从 JSON 文件载入重建参数"));
    exportParametersButton_ = new QPushButton(QStringLiteral("导出"), this);
    exportParametersButton_->setObjectName(QStringLiteral("exportReconParametersJson"));
    exportParametersButton_->setProperty("vgFluentRole", QStringLiteral("command"));
    exportParametersButton_->setToolTip(QStringLiteral("将当前重建参数保存为 JSON 文件"));
    parameterActions->addWidget(parametersButton_);
    parameterActions->addWidget(importParametersButton_);
    parameterActions->addWidget(exportParametersButton_);
    root->addLayout(parameterActions);

    actualBackend_ = new QLabel(this);
    actualBackend_->setObjectName(QStringLiteral("reconActualBackend"));
    actualBackend_->setTextFormat(Qt::PlainText);
    actualBackend_->setTextInteractionFlags(Qt::TextSelectableByMouse | Qt::TextSelectableByKeyboard);
    actualBackend_->setFocusPolicy(Qt::StrongFocus);
    actualBackend_->setWordWrap(true);
    actualBackend_->hide();
    backendPolicy_ = role(new QLabel(this), "caption");
    backendPolicy_->setObjectName(QStringLiteral("reconBackendPolicy"));
    backendPolicy_->hide();
    fallbackReason_ = new QLabel(this); // Compatibility accessor; shown once in the summary/tooltip.
    fallbackReason_->setTextFormat(Qt::PlainText);
    fallbackReason_->setObjectName(QStringLiteral("reconFallbackReason"));
    fallbackReason_->hide();

    status_ = role(new QLabel(this), "caption");
    status_->setWordWrap(true);
    status_->setObjectName(QStringLiteral("reconStatus"));
    status_->hide();
    root->addWidget(status_);
    progress_ = new QProgressBar(this);
    progress_->setObjectName(QStringLiteral("reconProgress"));
    progress_->setRange(0, 100);
    progress_->setFormat(QStringLiteral("%p%"));
    progress_->setTextVisible(true);
    resetProgress();
    progress_->hide();
    error_ = new QLabel(this);
    error_->setObjectName(QStringLiteral("reconError"));
    error_->setTextFormat(Qt::PlainText);
    error_->setWordWrap(true);
    error_->setVisible(false);
    root->addWidget(error_);
    root->addStretch();
    auto* footer = role(new QFrame(this), "footer");
    startButton_ = new QPushButton(QStringLiteral("开始重建"), footer);
    startButton_->setObjectName(QStringLiteral("startReconstruction"));
    vg::ui::fluent_detail::setLineIcon(*startButton_, QStringLiteral("play-circle"));
    startButton_->setProperty("vgPrimaryAction", true);
    startAction_ = new QStackedWidget(footer);
    startAction_->setObjectName(QStringLiteral("startReconstructionAction"));
    startAction_->addWidget(startButton_);
    startAction_->addWidget(progress_);
    startAction_->setCurrentWidget(startButton_);
    cancelButton_ = new QPushButton(QStringLiteral("取消重建"), footer);
    cancelButton_->setObjectName(QStringLiteral("cancelReconstruction"));
    vg::ui::fluent_detail::setLineIcon(*cancelButton_, QStringLiteral("stop-circle"));
    cancelButton_->setEnabled(false);
    auto* actions = new QGridLayout(footer);
    footerActions_ = actions;
    actions->setContentsMargins(0, 8, 0, 0);
    actions->setHorizontalSpacing(8);
    actions->setVerticalSpacing(8);
    actions->addWidget(startAction_, 0, 0);
    actions->addWidget(cancelButton_, 0, 1);
    root->addWidget(footer);
    updateFooterState();

    connect(parametersButton_, &QPushButton::clicked, this, &ReconPanel::openParameters);
    connect(importParametersButton_, &QPushButton::clicked, this, [this] {
        if (running_ || dialog_ || !isEnabled()) return;
        const auto path = QFileDialog::getOpenFileName(this, QStringLiteral("导入重建参数"), {},
            QStringLiteral("重建参数 JSON (*.json);;所有文件 (*.*)"));
        if (path.isEmpty()) return;
        QString error;
        if (!loadParametersJson(path, error)) {
            QMessageBox::critical(this, QStringLiteral("导入失败"), error);
            return;
        }
        setStatusText(QStringLiteral("重建参数已导入。"));
    });
    connect(exportParametersButton_, &QPushButton::clicked, this, [this] {
        if (running_ || dialog_ || !isEnabled()) return;
        auto path = QFileDialog::getSaveFileName(this, QStringLiteral("导出重建参数"), {},
            QStringLiteral("重建参数 JSON (*.json);;所有文件 (*.*)"));
        if (path.isEmpty()) return;
        if (QFileInfo(path).suffix().isEmpty()) path += QStringLiteral(".json");
        QString error;
        if (!saveParametersJson(path, error)) {
            QMessageBox::critical(this, QStringLiteral("导出失败"), error);
            return;
        }
        setStatusText(QStringLiteral("重建参数已导出。"));
    });
    connect(startButton_, &QPushButton::clicked, this, &ReconPanel::handleStartClicked);
    connect(cancelButton_, &QPushButton::clicked, this, &ReconPanel::cancelRequested);
    updateBackendPolicy();
    updateBackendObservation();
    emitValidationState();
}

QString ReconPanel::parametersError(const ParameterValues& values) const {
    const auto settings = values.snapshot();
    const auto& p = settings.parameters;
    constexpr auto maxDimension = static_cast<unsigned int>(projectionDimensionMax);
    QString error;
    const auto finite = [](float value) { return std::isfinite(static_cast<double>(value)); };
    const auto productFits = [](size_t width, size_t height, size_t depth, size_t elementSize) {
        const auto limit = static_cast<size_t>((std::numeric_limits<qsizetype>::max)()) / elementSize;
        if (width == 0 || height == 0 || height > limit / width) return false;
        return depth <= limit / (width * height);
    };

    if (p.ImageWidth < 2 || p.ImageHeight < 2 || !p.ImageQuantity)
        error = QStringLiteral("投影宽度、高度必须至少为 2，帧数必须大于零。");
    else if (p.ImageWidth > maxDimension || p.ImageHeight > maxDimension || p.ImageQuantity > maxDimension ||
             p.ImageFullWidth > maxDimension || p.ImageFullHeight > maxDimension)
        error = QStringLiteral("投影宽高、帧数和全幅探测器尺寸均不能超过 %1。投影元数据未被修改。").arg(projectionDimensionMax);
    else if (!productFits(p.ImageWidth, p.ImageHeight, p.ImageQuantity, sizeof(uint16_t)))
        error = QStringLiteral("UInt16 投影总字节数（宽 × 高 × 帧数 × 2）超过可寻址缓冲区的上限。");
    else if (!p.ImageFullWidth || !p.ImageFullHeight)
        error = QStringLiteral("请填写全幅探测器尺寸。");
    else if (p.ImageWidth != p.ImageFullWidth || p.ImageHeight != p.ImageFullHeight)
        error = QStringLiteral("重建要求全幅投影：投影宽高必须与全幅探测器的宽高相同。");
    else if (p.RotateDirection != 0 && p.RotateDirection != 1)
        error = QStringLiteral("旋转方向无效。");
    else if (p.DataType != RECON_DATA_FLOAT32 && p.DataType != RECON_DATA_UINT16)
        error = QStringLiteral("输出数据类型无效。");
    else if (!finite(p.StartAngle) || !finite(p.AngleExtent) || !finite(p.DetectorOffsetV) ||
             !finite(p.DetectorOffsetH) || !finite(p.AxisRotateX) || !finite(p.AxisRotateY) ||
             !finite(p.AxisOffsetH) || !finite(p.VoxelxOffset) || !finite(p.VoxelyOffset) ||
             !finite(p.VoxelzOffset) || !finite(p.VoxelxRotate) || !finite(p.VoxelyRotate) ||
             !finite(p.VoxelzRotate))
        error = QStringLiteral("偏移、旋转和扫描角度必须为有限数值。");
    else if (!std::isfinite(p.SDD) || !std::isfinite(p.SOD) || p.SDD <= 0 || p.SOD <= 0 || p.SDD <= p.SOD)
        error = QStringLiteral("扫描几何必须满足 SDD > SOD > 0。");
    else if (std::abs(p.AxisOffsetH) >= p.SOD)
        error = QStringLiteral("转轴水平偏移的绝对值必须小于 SOD。");
    else if (!axisPointsTowardNominalZ(p))
        error = QStringLiteral("转轴必须朝向名义 +Z 且与参考中平面相交（归一化轴向 Z 分量须大于 0.0001）。");
    else if (!std::isfinite(p.PxSize) || !std::isfinite(p.PySize) || p.PxSize <= 0 || p.PySize <= 0)
        error = QStringLiteral("行、列像元间距必须大于零。");
    else if (p.AngleExtent <= 0)
        error = QStringLiteral("扫描角度范围必须大于零。");
    else if (!finite(p.RxStep) || !finite(p.RyStep) || !finite(p.RzStep) ||
             !p.Rxn || !p.Ryn || !p.Rzn || p.RxStep <= 0 || p.RyStep <= 0 || p.RzStep <= 0)
        error = QStringLiteral("输出体的体素数和体素间距必须大于零。");
    else if (!productFits(p.Rxn, p.Ryn, p.Rzn,
                          p.DataType == RECON_DATA_FLOAT32 ? sizeof(float) : sizeof(uint16_t)))
        error = QStringLiteral("输出体超过可寻址缓冲区的上限。");
    else if (loadedProjectionDimensions_[0] && (p.ImageWidth != loadedProjectionDimensions_[0] ||
             p.ImageHeight != loadedProjectionDimensions_[1] || p.ImageQuantity != loadedProjectionDimensions_[2]))
        error = QStringLiteral("投影宽度、高度和帧数必须与已加载数据一致。");
    else if (!std::isfinite(settings.filterCutoff) || !(settings.filterCutoff > 0.0 && settings.filterCutoff <= 1.0))
        error = QStringLiteral("滤波截止频率必须在 (0, 1] 范围内。");
    else if (!std::isfinite(settings.verticalSmoothing) || settings.verticalSmoothing < 0.0 || settings.verticalSmoothing > 0.25)
        error = QStringLiteral("垂直抗混叠平滑权重必须在 [0, 0.25] 范围内。");
    else if (!settings.brightField.path.isEmpty() && !QFileInfo(settings.brightField.path).isFile())
        error = QStringLiteral("明场文件不存在或不是普通文件。请在「校正」页重新选择，或清除后使用默认明场。");
    return error;
}

bool ReconPanel::BrightFieldInput::isTiff() const {
    const auto suffix = QFileInfo(path).suffix();
    return suffix.compare(QStringLiteral("tif"), Qt::CaseInsensitive) == 0 ||
           suffix.compare(QStringLiteral("tiff"), Qt::CaseInsensitive) == 0;
}

ReconPanel::ReconstructionSettings ReconPanel::ParameterValues::snapshot() const {
    ReconstructionSettings result;
    auto& p = result.parameters;
    p.ImageWidth = projection[0]; p.ImageHeight = projection[1];
    p.ImageFullWidth = projection[2]; p.ImageFullHeight = projection[3]; p.ImageQuantity = projection[4];
    p.RotateDirection = direction;
    p.StartAngle = static_cast<float>(startAngle); p.AngleExtent = static_cast<float>(angleExtent);
    p.SDD = static_cast<float>(sdd); p.SOD = static_cast<float>(sod);
    p.PxSize = static_cast<float>(px); p.PySize = static_cast<float>(py);
    p.DetectorOffsetV = static_cast<float>(detectorOffsetV); p.DetectorOffsetH = static_cast<float>(detectorOffsetH);
    p.AxisRotateX = static_cast<float>(axisRotateX); p.AxisRotateY = static_cast<float>(axisRotateY);
    p.AxisOffsetH = static_cast<float>(axisOffsetH);
    p.DataType = dataType;
    p.Rxn = counts[0]; p.Ryn = counts[1]; p.Rzn = counts[2];
    p.RxStep = static_cast<float>(spacing[0]); p.RyStep = static_cast<float>(spacing[1]); p.RzStep = static_cast<float>(spacing[2]);
    p.VoxelxOffset = static_cast<float>(pose.offsetMm[0]); p.VoxelyOffset = static_cast<float>(pose.offsetMm[1]); p.VoxelzOffset = static_cast<float>(pose.offsetMm[2]);
    p.VoxelxRotate = static_cast<float>(pose.rotationDegrees[0]); p.VoxelyRotate = static_cast<float>(pose.rotationDegrees[1]); p.VoxelzRotate = static_cast<float>(pose.rotationDegrees[2]);
    result.backend = backend;
    result.brightField = brightField;
    result.parkerMode = parkerMode;
    result.parkerWeighting = parkerMode != RECON_PARKER_OFF;
    result.filterType = filterType;
    result.filterCutoff = filterCutoff;
    result.verticalSmoothing = verticalSmoothing;
    result.subvoxelSupersampling = subvoxelSupersampling;
    return result;
}

ReconPanel::ReconstructionSettings ReconPanel::reconstructionSettings() const {
    auto settings = values_.snapshot();
    settings.brightField.width = loadedProjectionDimensions_[0];
    settings.brightField.height = loadedProjectionDimensions_[1];
    return settings;
}
ReconParam ReconPanel::reconstructionParameters() const { return reconstructionSettings().parameters; }
std::array<unsigned int, 3> ReconPanel::outputGridCounts() const noexcept { return values_.counts; }
std::array<double, 3> ReconPanel::outputGridSpacing() const noexcept { return values_.spacing; }

bool ReconPanel::setOutputGridCounts(const std::array<unsigned int, 3>& counts) {
    if (running_ || std::any_of(counts.begin(), counts.end(), [](unsigned int count) {
            return count == 0 || count > 16384;
        }))
        return false;
    if (values_.counts == counts) return true;
    values_.counts = counts;
    publishParameters();
    return true;
}

bool ReconPanel::validateParameters(QString* errorMessage) const {
    const auto error = parametersError(values_);
    if (errorMessage) *errorMessage = error;
    return error.isEmpty();
}

bool ReconPanel::setOutputGridSpacing(const std::array<double, 3>& spacing) {
    if (running_ || std::any_of(spacing.begin(), spacing.end(), [](double value) {
            return !std::isfinite(value) || value <= 0.0 || value > 1000.0 ||
                   static_cast<float>(value) <= 0.0f;
        }))
        return false;
    if (values_.spacing == spacing) return true;
    values_.spacing = spacing;
    publishParameters();
    return true;
}

bool ReconPanel::saveParametersJson(const QString& path, QString& error) const {
    if (path.trimmed().isEmpty()) {
        error = QStringLiteral("请选择 JSON 保存路径。");
        return false;
    }
    const auto& values = values_;
    const auto json = nlohmann::json{
        {"projection", {{"width", values.projection[0]}, {"height", values.projection[1]},
                         {"fullWidth", values.projection[2]}, {"fullHeight", values.projection[3]},
                         {"frames", values.projection[4]}}},
        {"geometry", {{"sddMm", values.sdd}, {"sodMm", values.sod}, {"pixelSpacingMm", {values.px, values.py}},
                       {"startAngleDegrees", values.startAngle}, {"angleExtentDegrees", values.angleExtent},
                       {"rotateDirection", values.direction},
                       {"detectorOffsetMm", {values.detectorOffsetV, values.detectorOffsetH}},
                       {"axisRotateDegrees", {values.axisRotateX, values.axisRotateY}},
                       {"axisOffsetHMm", values.axisOffsetH}}},
        {"output", {{"voxelCounts", values.counts}, {"spacingMm", values.spacing},
                     {"centerOffsetMm", values.pose.offsetMm}, {"rotationDegrees", values.pose.rotationDegrees},
                     {"dataType", values.dataType}}},
        {"fdk", {{"backend", static_cast<int>(values.backend)},
                  {"parkerWeighting", values.parkerMode != RECON_PARKER_OFF},
                  {"parkerMode", values.parkerMode},
                  {"filterType", static_cast<int>(values.filterType)},
                  {"filterCutoff", values.filterCutoff}, {"verticalSmoothing", values.verticalSmoothing},
                  {"subvoxelSupersampling", values.subvoxelSupersampling}}},
        {"brightField", {{"path", values.brightField.path.toUtf8().toStdString()},
                          {"sourceBigEndian", values.brightField.sourceBigEndian},
                          {"headerOffset", values.brightField.headerOffset}}}
    };
    const auto payload = QByteArray::fromStdString(json.dump(2));
    QSaveFile file(path);
    if (!file.open(QIODevice::WriteOnly) || file.write(payload) != payload.size() || !file.commit()) {
        error = file.errorString();
        return false;
    }
    error.clear();
    return true;
}

bool ReconPanel::loadParametersJson(const QString& path, QString& error) {
    if (running_ || dialog_ || !isEnabled()) {
        error = QStringLiteral("重建参数当前不可更改。");
        return false;
    }
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly)) {
        error = file.errorString();
        return false;
    }
    nlohmann::json json;
    try {
        json = nlohmann::json::parse(file.readAll().toStdString());
    } catch (const nlohmann::json::exception& exception) {
        error = QStringLiteral("JSON 格式无效：%1").arg(QString::fromUtf8(exception.what()));
        return false;
    }
    if (!json.is_object()) {
        error = QStringLiteral("JSON 文件内容无效。");
        return false;
    }
    const auto requiredObject = [&json](const char* key) -> const nlohmann::json* {
        const auto found = json.find(key);
        return found != json.end() && found->is_object() ? &*found : nullptr;
    };
    const auto* projection = requiredObject("projection");
    const auto* geometry = requiredObject("geometry");
    const auto* output = requiredObject("output");
    const auto* fdk = requiredObject("fdk");
    const auto* algorithm = fdk ? nullptr : requiredObject("algorithm");
    // Older parameter files called this group "algorithm".  The current
    // application only exposes the FDK path, but the fields used by that path
    // are unchanged, so accept the legacy name when no current group exists.
    const auto* reconstruction = fdk ? fdk : algorithm;
    const auto* brightField = requiredObject("brightField");
    if (!projection || !geometry || !output || !reconstruction || !brightField) {
        error = QStringLiteral("JSON 缺少必要参数分组。");
        return false;
    }
    if (algorithm) {
        int algorithmId = 0;
        if (!readJsonInt(*algorithm, "id", algorithmId) || algorithmId != 0) {
            error = QStringLiteral("当前版本只支持 FDK 重建参数。");
            return false;
        }
    }
    ParameterValues draft = values_;
    std::array<std::uint64_t, 5> projectionValues{};
    constexpr std::array projectionKeys{"width", "height", "fullWidth", "fullHeight", "frames"};
    for (std::size_t index = 0; index < projectionValues.size(); ++index) {
        if (!readJsonUnsigned(*projection, projectionKeys[index], projectionValues[index]) ||
            projectionValues[index] > std::numeric_limits<unsigned int>::max()) {
            error = QStringLiteral("投影尺寸参数格式无效。");
            return false;
        }
    }
    for (std::size_t index = 0; index < projectionValues.size(); ++index)
        draft.projection[index] = static_cast<unsigned int>(projectionValues[index]);
    if (loadedProjectionDimensions_[0]) {
        if (draft.projection[0] != loadedProjectionDimensions_[0] ||
            draft.projection[1] != loadedProjectionDimensions_[1] ||
            draft.projection[4] != loadedProjectionDimensions_[2]) {
            error = QStringLiteral("JSON 中的投影宽、高或帧数与当前已加载投影不匹配。");
            return false;
        }
        draft.projection[0] = loadedProjectionDimensions_[0];
        draft.projection[1] = loadedProjectionDimensions_[1];
        draft.projection[4] = loadedProjectionDimensions_[2];
    }
    std::array<double, 2> pixelSpacingValues{};
    std::array<double, 2> detectorOffsetValues{};
    std::array<double, 2> axisRotateValues{};
    std::array<double, 3> spacingValues{};
    if (!readJsonNumber(*geometry, "sddMm", draft.sdd) || !readJsonNumber(*geometry, "sodMm", draft.sod) ||
        !readJsonFiniteArray(geometry->value("pixelSpacingMm", nlohmann::json{}), pixelSpacingValues) ||
        !readJsonNumber(*geometry, "startAngleDegrees", draft.startAngle) ||
        !readJsonNumber(*geometry, "angleExtentDegrees", draft.angleExtent) ||
        !readJsonInt(*geometry, "rotateDirection", draft.direction) ||
        !readJsonFiniteArray(geometry->value("detectorOffsetMm", nlohmann::json{}), detectorOffsetValues) ||
        !readJsonFiniteArray(geometry->value("axisRotateDegrees", nlohmann::json{}), axisRotateValues) ||
        !readJsonNumber(*geometry, "axisOffsetHMm", draft.axisOffsetH)) {
        error = QStringLiteral("扫描几何参数格式无效。");
        return false;
    }
    draft.px = pixelSpacingValues[0];
    draft.py = pixelSpacingValues[1];
    draft.detectorOffsetV = detectorOffsetValues[0];
    draft.detectorOffsetH = detectorOffsetValues[1];
    draft.axisRotateX = axisRotateValues[0];
    draft.axisRotateY = axisRotateValues[1];
    if (!readJsonUnsignedArray(output->value("voxelCounts", nlohmann::json{}), draft.counts) ||
        !readJsonFiniteArray(output->value("spacingMm", nlohmann::json{}), spacingValues) ||
        !readJsonFiniteArray(output->value("centerOffsetMm", nlohmann::json{}), draft.pose.offsetMm) ||
        !readJsonFiniteArray(output->value("rotationDegrees", nlohmann::json{}), draft.pose.rotationDegrees) ||
        !readJsonInt(*output, "dataType", draft.dataType)) {
        error = QStringLiteral("输出体参数格式无效。");
        return false;
    }
    draft.spacing = spacingValues;
    int backend = 0;
    int filter = 0;
    const auto parker = reconstruction->find("parkerWeighting");
    if (!readJsonInt(*reconstruction, "backend", backend) ||
        parker == reconstruction->end() || !parker->is_boolean() ||
        !readJsonInt(*reconstruction, "filterType", filter)) {
        error = QStringLiteral("FDK 参数格式无效。");
        return false;
    }
    // Backend value 0 meant Automatic in older parameter files. Migrate it to CUDA.
    draft.backend = backend == 0 ? BackendSelection::ForceCuda : static_cast<BackendSelection>(backend);
    draft.parkerWeighting = parker->get<bool>();
    draft.parkerMode = draft.parkerWeighting ? RECON_PARKER_STANDARD : RECON_PARKER_OFF;
    if (reconstruction->contains("parkerMode")) {
        if (!readJsonInt(*reconstruction, "parkerMode", draft.parkerMode) ||
            draft.parkerMode < RECON_PARKER_OFF || draft.parkerMode > RECON_PARKER_FREQUENCY_SPLIT) {
            error = QStringLiteral("FDK 短扫冗余加权模式无效。");
            return false;
        }
        draft.parkerWeighting = draft.parkerMode != RECON_PARKER_OFF;
    }
    draft.filterType = filter == RECON_FILTER_HANN_RAM_LAK_LEGACY
        ? RECON_FILTER_HANN_RAM_LAK_GEOMETRIC_SCALE : static_cast<ReconFilterType>(filter);
    draft.filterCutoff = 1.0;
    if (reconstruction->contains("filterCutoff")) {
        if (!readJsonNumber(*reconstruction, "filterCutoff", draft.filterCutoff)) {
            error = QStringLiteral("FDK 滤波截止频率格式无效。");
            return false;
        }
    }
    draft.verticalSmoothing = 0.0;
    if (reconstruction->contains("verticalSmoothing")) {
        if (!readJsonNumber(*reconstruction, "verticalSmoothing", draft.verticalSmoothing)) {
            error = QStringLiteral("FDK 垂直平滑参数格式无效。");
            return false;
        }
    }
    draft.subvoxelSupersampling = false;
    if (reconstruction->contains("subvoxelSupersampling")) {
        const auto subvoxel = reconstruction->find("subvoxelSupersampling");
        if (!subvoxel->is_boolean()) {
            error = QStringLiteral("FDK 亚体素超采样参数格式无效。");
            return false;
        }
        draft.subvoxelSupersampling = subvoxel->get<bool>();
    }
    const auto brightPath = brightField->find("path");
    const auto endian = brightField->find("sourceBigEndian");
    std::uint64_t headerOffset = 0;
    if (brightPath == brightField->end() || !brightPath->is_string() ||
        endian == brightField->end() || !endian->is_boolean() ||
        !readJsonUnsigned(*brightField, "headerOffset", headerOffset)) {
        error = QStringLiteral("明场参数格式无效。");
        return false;
    }
    const auto brightPathUtf8 = brightPath->get<std::string>();
    draft.brightField.path = QString::fromUtf8(brightPathUtf8.data(), static_cast<qsizetype>(brightPathUtf8.size()));
    draft.brightField.width = loadedProjectionDimensions_[0];
    draft.brightField.height = loadedProjectionDimensions_[1];
    draft.brightField.sourceBigEndian = endian->get<bool>();
    draft.brightField.headerOffset = headerOffset;
    if (draft.backend != BackendSelection::ForceCuda &&
        draft.backend != BackendSelection::ForceVulkanCompute && draft.backend != BackendSelection::ForceCpu) {
        error = QStringLiteral("重建后端策略无效。");
        return false;
    }
    if ((draft.filterType != RECON_FILTER_RAMP && draft.filterType != RECON_FILTER_HANN_RAM_LAK &&
         draft.filterType != RECON_FILTER_HANN_RAM_LAK_GEOMETRIC_SCALE &&
         draft.filterType != RECON_FILTER_HANN_RAM_LAK_LEGACY &&
         draft.filterType != RECON_FILTER_COSINE_GEOMETRIC_SCALE &&
         draft.filterType != RECON_FILTER_HAMMING_GEOMETRIC_SCALE) ||
        !std::isfinite(draft.filterCutoff) || !(draft.filterCutoff > 0.0 && draft.filterCutoff <= 1.0) ||
        !std::isfinite(draft.verticalSmoothing) || draft.verticalSmoothing < 0.0 || draft.verticalSmoothing > 0.25 ||
        headerOffset > static_cast<std::uint64_t>(std::numeric_limits<int>::max()) ||
        draft.sdd > 1000000 || draft.sod > 1000000 || draft.px > 10000 || draft.py > 10000 ||
        std::abs(draft.startAngle) > 100000 || draft.angleExtent > 100000 ||
        std::abs(draft.detectorOffsetV) > 100000 || std::abs(draft.detectorOffsetH) > 100000 ||
        std::abs(draft.axisRotateX) > 180 || std::abs(draft.axisRotateY) > 180 ||
        std::abs(draft.axisOffsetH) > 100000 ||
        std::any_of(draft.counts.begin(), draft.counts.end(), [](unsigned int count) { return count > 16384; }) ||
        std::any_of(draft.spacing.begin(), draft.spacing.end(), [](double value) { return std::abs(value) > 1000; }) ||
        !canSetOutputPose(draft.pose)) {
        error = QStringLiteral("参数超出界面允许范围。");
        return false;
    }
    const auto draftError = parametersError(draft);
    if (!draftError.isEmpty()) {
        error = draftError;
        return false;
    }
    if (previewOutputPose_ && (draft.pose != values_.pose || draft.axisOffsetH != values_.axisOffsetH ||
        draft.axisRotateX != values_.axisRotateX || draft.axisRotateY != values_.axisRotateY)) {
        QString previewError;
        if (!previewOutputPose_(draft.snapshot().parameters, previewError)) {
            error = previewError;
            return false;
        }
    }
    const auto oldBackend = values_.backend;
    values_ = std::move(draft);
    publishParameters();
    if (oldBackend != values_.backend) Q_EMIT backendSelectionChanged(values_.backend);
    error.clear();
    return true;
}

ReconPanel::BackendSelection ReconPanel::backendSelection() const { return values_.backend; }
bool ReconPanel::isRunning() const noexcept { return running_; }

void ReconPanel::setProjectionDimensions(unsigned int width, unsigned int height, unsigned int fullWidth,
                                         unsigned int fullHeight, unsigned int quantity) {
    if (running_ || !width || !height || !fullWidth || !fullHeight || !quantity) return;
    const std::array dimensions{width, height, fullWidth, fullHeight, quantity};
    if (dialog_) dialog_->reject(); // The draft belongs to the previous projection.
    if (dimensions == values_.projection && values_.brightField.path.isEmpty()) return;
    values_.projection = dimensions;
    values_.brightField = {};
    publishParameters();
}

std::array<unsigned int, 5> ReconPanel::projectionDimensions() const { return values_.projection; }
bool ReconPanel::applyCalibration(const CalibResult& result) {
    if (running_ || !validCalibrationGeometry(result)) return false;
    values_.sdd = result.SDD;
    values_.sod = result.SOD;
    values_.detectorOffsetH = result.DetectorOffsetH;
    values_.detectorOffsetV = result.DetectorOffsetV;
    values_.axisRotateX = result.AxisRotateX;
    values_.axisRotateY = result.AxisRotateY;
    values_.axisOffsetH = result.AxisOffsetH;
    publishParameters();
    return true;
}

bool ReconPanel::applyCalibration(const CalibResult& result, const CalibConfig& config) {
    if (running_ || !std::isfinite(config.PxSize) || !std::isfinite(config.PySize) ||
        config.PxSize <= 0.0 || config.PySize <= 0.0 || config.ImageWidth == 0 ||
        config.ImageHeight == 0 || config.ImageQuantity == 0 ||
        !std::isfinite(config.AngleExtent) || config.AngleExtent <= 0.0 ||
        (config.RotateDirection != 0 && config.RotateDirection != 1) ||
        (loadedProjectionDimensions_[0] &&
         (config.ImageWidth != loadedProjectionDimensions_[0] ||
          config.ImageHeight != loadedProjectionDimensions_[1] ||
          config.ImageQuantity != loadedProjectionDimensions_[2]))) return false;
    if (dialog_) dialog_->reject();
    if (!validCalibrationGeometry(result)) return false;
    values_.sdd = result.SDD;
    values_.sod = result.SOD;
    values_.detectorOffsetH = result.DetectorOffsetH;
    values_.detectorOffsetV = result.DetectorOffsetV;
    values_.axisRotateX = result.AxisRotateX;
    values_.axisRotateY = result.AxisRotateY;
    values_.axisOffsetH = result.AxisOffsetH;
    values_.px = config.PxSize;
    values_.py = config.PySize;
    values_.angleExtent = config.AngleExtent;
    values_.direction = config.RotateDirection;
    publishParameters();
    return true;
}
QPushButton* ReconPanel::parametersButton() const noexcept { return parametersButton_; }
QPushButton* ReconPanel::startButton() const noexcept { return startButton_; }
QPushButton* ReconPanel::cancelButton() const noexcept { return cancelButton_; }
QLabel* ReconPanel::statusLabel() const noexcept { return status_; }
QLabel* ReconPanel::actualBackendLabel() const noexcept { return actualBackend_; }
QLabel* ReconPanel::fallbackReasonLabel() const noexcept { return fallbackReason_; }
QLabel* ReconPanel::errorLabel() const noexcept { return error_; }
QProgressBar* ReconPanel::progressBar() const noexcept { return progress_; }

void ReconPanel::setFooterActionWidget(QWidget* widget) {
    if (footerAction_ == widget) return;
    if (footerAction_) footerAction_->hide();
    footerAction_ = widget;
    if (footerAction_ && footerActions_) footerActions_->addWidget(footerAction_, 0, 1);
    updateFooterState();
}

void ReconPanel::updateFooterState() {
    // The right footer slot is a single position: the cancel action while a
    // reconstruction runs, otherwise the externally supplied action widget
    // (e.g. save volume / the disabled "save data" placeholder).
    cancelButton_->setVisible(running_);
    cancelButton_->setEnabled(running_);
    if (footerAction_) footerAction_->setVisible(!running_);
}

void ReconPanel::setBackendSelection(BackendSelection selection) {
    if (running_ || selection == values_.backend ||
        actualName(static_cast<ReconBackend>(selection)).isEmpty()) return;
    if (dialog_) dialog_->reject();
    values_.backend = selection;
    publishParameters();
    Q_EMIT backendSelectionChanged(selection);
}

void ReconPanel::updateBackendPolicy() {
    const auto requested = running_ ? requestedBackend_ : backendSelection();
    const auto explicitName = actualName(static_cast<ReconBackend>(requested));
    backendPolicy_->setText(QStringLiteral("重建后端：%1").arg(explicitName));
}

void ReconPanel::setProjectionInput(const std::array<unsigned int, 3>& dimensions, const QString& error) {
    const bool newDimensions = dimensions != loadedProjectionDimensions_;
    loadedProjectionDimensions_ = dimensions;
    projectionError_ = error;
    if (newDimensions && dialog_) dialog_->reject();
    if (dimensions[0] && dimensions[1] && dimensions[2] &&
        (values_.projection[0] != dimensions[0] || values_.projection[1] != dimensions[1] ||
         values_.projection[4] != dimensions[2])) {
        // The installed stack is authoritative even if no import-geometry notification preceded it.
        setProjectionDimensions(dimensions[0], dimensions[1], dimensions[0], dimensions[1], dimensions[2]);
        return;
    }
    emitValidationState();
}

QString ReconPanel::startError() const {
    if (!projectionError_.isEmpty()) return projectionError_;
    if (!loadedProjectionDimensions_[0]) return QStringLiteral("当前没有可用的投影数据，无法开始重建。");
    return parametersError(values_);
}

ReconPanel::OutputPose ReconPanel::outputPose() const noexcept { return values_.pose; }

bool ReconPanel::canSetOutputPose(const OutputPose& pose) noexcept {
    return std::all_of(pose.offsetMm.begin(), pose.offsetMm.end(),
                       [](double value) { return std::abs(value) <= outputOffsetLimitMm; }) &&
           std::all_of(pose.rotationDegrees.begin(), pose.rotationDegrees.end(),
                       [](double value) { return std::abs(value) <= outputRotationLimitDegrees; });
}

void ReconPanel::setOutputPoseFromView(const OutputPose& pose) {
    if (!canSetOutputPose(pose) || values_.pose == pose) return;
    values_.pose = pose;
    publishParameters();
}

bool ReconPanel::applyOutputPose(const OutputPose& pose, QString& error) {
    if (running_ || !canSetOutputPose(pose)) {
        error = QStringLiteral("重建输出位姿超出允许范围，未应用。");
        return false;
    }
    if (values_.pose == pose) {
        error.clear();
        return true;
    }
    ParameterValues draft = values_;
    draft.pose = pose;
    if (previewOutputPose_) {
        QString previewError;
        if (!previewOutputPose_(draft.snapshot().parameters, previewError)) {
            error = previewError;
            return false;
        }
    }
    values_ = std::move(draft);
    publishParameters();
    error.clear();
    return true;
}

void ReconPanel::setOutputPosePreview(OutputPosePreview preview) {
    previewOutputPose_ = std::move(preview);
}

void ReconPanel::openParameters() {
    if (running_ || !isEnabled() || dialog_) return;
    auto* dialog = new ParametersDialog(*this);
    dialog_ = dialog;
    parametersButton_->setEnabled(false);
    importParametersButton_->setEnabled(false);
    exportParametersButton_->setEnabled(false);
    startButton_->setEnabled(false);
    connect(dialog, &QDialog::finished, this, [this, dialog](int result) {
        if (dialog_ != dialog) return;
        dialog_.clear();
        dialog->deleteLater();
        parametersButton_->setEnabled(!running_);
        importParametersButton_->setEnabled(!running_);
        exportParametersButton_->setEnabled(!running_);
        if (result != QDialog::Accepted || !dialog->validated() || running_ || !isEnabled()) {
            startButton_->setEnabled(!running_ && startError().isEmpty());
            return;
        }
        const auto oldBackend = values_.backend;
        values_ = dialog->takeDraft();
        publishParameters();
        if (oldBackend != values_.backend) Q_EMIT backendSelectionChanged(values_.backend);
    });
    dialog->open();
}

void ReconPanel::publishParameters() {
    updateBackendPolicy();
    emitValidationState();
    Q_EMIT parametersChanged();
}

void ReconPanel::setRunning(bool running) {
    if (!running) activeReconRequestId_ = 0;
    running_ = running;
    startAction_->setCurrentWidget(running_ ? static_cast<QWidget*>(progress_) : static_cast<QWidget*>(startButton_));
    if (running_ && dialog_) dialog_->reject();
    parametersButton_->setEnabled(!running_ && !dialog_);
    importParametersButton_->setEnabled(!running_ && !dialog_);
    exportParametersButton_->setEnabled(!running_ && !dialog_);
    updateFooterState();
    updateBackendPolicy();
    updateBackendObservation();
    startButton_->setEnabled(!running_ && !dialog_ && startError().isEmpty());
}
void ReconPanel::setStatusText(const QString& text) { status_->setText(text); status_->setVisible(!text.isEmpty()); }
void ReconPanel::setProgress(int percent, const QString& text) { progress_->setValue(qBound(0, percent, 100)); if (!text.isEmpty()) setStatusText(text); }
void ReconPanel::resetProgress() { progress_->setValue(0); }
void ReconPanel::beginReconRequest(quint64 requestId) {
    if (!requestId || requestId <= lastReconRequestId_) return;
    lastReconRequestId_ = activeReconRequestId_ = requestId;
    hasStarted_ = true;
    requestedBackend_ = backendSelection();
    actualBackendValue_.clear();
    backendFallbackReason_.clear();
    setRunning(true);
}

void ReconPanel::setReconActualBackend(quint64 requestId, const QString& backend, const QString& reason) {
    if (!requestId || requestId != activeReconRequestId_) return;
    const auto value = backend.trimmed();
    const auto folded = value.toCaseFolded();
    if (folded.isEmpty() || folded == QStringLiteral("automatic") || folded == QStringLiteral("none") ||
        folded == QStringLiteral("not started") || folded == QStringLiteral("pending") ||
        folded == QStringLiteral("unknown")) return;
    actualBackendValue_ = value;
    backendFallbackReason_ = reason.trimmed();
    updateBackendObservation();
}

void ReconPanel::finishReconRequest(quint64 requestId, const QString& status) {
    if (!requestId || requestId != activeReconRequestId_) return;
    setRunning(false);
    setStatusText(status);
}

void ReconPanel::updateBackendObservation() {
    auto text = actualBackendValue_;
    if (text.isEmpty()) {
        text = running_ ? QStringLiteral("正在选择…")
                        : hasStarted_ ? QStringLiteral("未选定后端") : QStringLiteral("尚未开始");
    } else if (!backendFallbackReason_.isEmpty()) {
        text += QStringLiteral(" · ") + backendReasonText(backendFallbackReason_);
    }
    // No modal notification; keep the raw diagnostic available without
    // repeating the human-friendly fallback message in another row.
    const auto& detail = backendFallbackReason_;
    if (fallbackReason_->text() != detail) fallbackReason_->setText(detail);
    if (actualBackend_->toolTip() != detail) actualBackend_->setToolTip(detail);
    if (actualBackend_->text() != text) {
        actualBackend_->setText(text);
        actualBackend_->setAccessibleName(QStringLiteral("本次重建后端：%1").arg(text));
    }
}
void ReconPanel::setErrorText(const QString& error) { error_->setText(error); error_->setVisible(!error.isEmpty()); }
void ReconPanel::clearError() { setErrorText(QString()); }

void ReconPanel::handleStartClicked() {
    if (running_ || dialog_ || !isEnabled()) return;
    if (emitValidationState()) Q_EMIT startRequested();
}
bool ReconPanel::emitValidationState() {
    const QString message = startError();
    const bool valid = message.isEmpty();
    startButton_->setEnabled(valid && !running_ && !dialog_);
    if (!running_) setErrorText(loadedProjectionDimensions_[0] ? message : QString{});
    Q_EMIT validationChanged(valid, message);
    return valid;
}
