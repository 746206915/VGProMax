#include "RawImportDialog.h"
#include "../widgets/FluentControlsStyle.h"
#include "../widgets/WheelNeutralEditors.h"

#include <QComboBox>
#include <QDoubleSpinBox>
#include <QFileDialog>
#include <QFileInfo>
#include <QFormLayout>
#include <QFrame>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QPointer>
#include <QPushButton>
#include <QRegularExpression>
#include <QScreen>
#include <QScrollArea>
#include <QSpinBox>
#include <QStyle>
#include <QVBoxLayout>

#include <array>
#include <limits>
#include <utility>

namespace {
bool isTiffPath(const QString& path) {
    const auto suffix = QFileInfo(path).suffix().toLower();
    return suffix == QStringLiteral("tif") || suffix == QStringLiteral("tiff");
}

QString rawScalarAlias(const QString& path) {
    static const QRegularExpression scalarAlias(
        QStringLiteral(R"((?:^|[^A-Za-z0-9])(unsigned8|signed8|uint8|int8|u8|s8|i8|byte|sbyte|unsigned16|signed16|uint16|int16|u16|s16|i16|ushort|short|unsigned32|signed32|uint32|int32|u32|s32|i32|float32|f32|single|float)(?:$|[^A-Za-z0-9]))"),
        QRegularExpression::CaseInsensitiveOption);
    return scalarAlias.match(QFileInfo(path).completeBaseName()).captured(1).toLower();
}

bool isInteger32Alias(const QString& alias) {
    return alias == QStringLiteral("unsigned32") || alias == QStringLiteral("uint32") ||
           alias == QStringLiteral("u32") || alias == QStringLiteral("signed32") ||
           alias == QStringLiteral("int32") || alias == QStringLiteral("s32") || alias == QStringLiteral("i32");
}

QString integer32ImportError() {
    return QStringLiteral("32 位整数 RAW 导入不受支持，请将数据转换为 Float32。");
}
}

RawImportDialog::RawImportDialog(QWidget* parent, const QString& initialPath, int initialKind)
    : QDialog(parent) {
    const auto tag = [](QWidget* widget, const char* name) { widget->setProperty("vgFluentRole", QString::fromLatin1(name)); };
    const auto heading = [tag](QWidget* parentWidget, const QString& text, const char* type) {
        auto* label = new QLabel(text, parentWidget);
        tag(label, type);
        label->setWordWrap(true);
        return label;
    };
    setProperty("vgFluentForm", true);
    tag(this, "shell");
    setWindowTitle(QStringLiteral("加载 RAW / TIFF 数据"));
    const bool initialRawProjection = initialKind == 1 && !isTiffPath(initialPath);
    const int preferredHeight = initialRawProjection ? 550 : 575;
    constexpr int windowFrameAllowance = 48;
    const auto* targetScreen = parent ? parent->screen() : screen();
    const int contentHeight = targetScreen
        ? qBound(1, targetScreen->availableGeometry().height() - windowFrameAllowance, preferredHeight)
        : preferredHeight;
    resize(initialRawProjection ? 590 : 710, contentHeight);

    auto* root = new QVBoxLayout(this);
    root->setContentsMargins(16, 16, 16, 16);
    root->setSpacing(16);
    auto* header = new QVBoxLayout;
    header->setContentsMargins(0, 0, 0, 0);
    header->setSpacing(4);
    header->addWidget(heading(this, QStringLiteral("加载 RAW / TIFF 数据"), "title"));
    header->addWidget(heading(this, QStringLiteral("选择数据用途，并核对导入参数。"), "caption"));
    root->addLayout(header);

    scroll_ = new QScrollArea(this);
    scroll_->setFrameShape(QFrame::NoFrame);
    scroll_->setWidgetResizable(true);
    auto* page = new QWidget;
    tag(page, "page");
    scroll_->setWidget(page);
    root->addWidget(scroll_, 1);
    auto* body = new QVBoxLayout(page);
    body->setContentsMargins(0, 0, 0, 0);
    body->setSpacing(16);
    const auto makeCard = [page, tag, heading](const QString& title) {
        auto* card = new QFrame(page);
        tag(card, "card");
        auto* layout = new QVBoxLayout(card);
        layout->setContentsMargins(4, 4, 4, 4);
        layout->setSpacing(8);
        layout->addWidget(heading(card, title, "section"));
        auto* form = new QFormLayout;
        form->setLabelAlignment(Qt::AlignLeft | Qt::AlignVCenter);
        form->setFieldGrowthPolicy(QFormLayout::AllNonFixedFieldsGrow);
        form->setRowWrapPolicy(QFormLayout::WrapLongRows);
        form->setHorizontalSpacing(12);
        form->setVerticalSpacing(4);
        layout->addLayout(form);
        return std::pair{card, form};
    };

    const auto [fileCard, source] = makeCard(QStringLiteral("数据源"));
    auto* fileRow = new QWidget(fileCard);
    auto* fileLayout = new QHBoxLayout(fileRow);
    fileLayout->setContentsMargins(0, 0, 0, 0);
    fileLayout->setSpacing(8);
    path_ = new QLineEdit(fileRow);
    path_->setObjectName(QStringLiteral("rawImportPath"));
    path_->setAccessibleName(QStringLiteral("数据文件路径"));
    path_->setPlaceholderText(QStringLiteral("选择或拖入 .raw / .tif / .tiff 文件"));
    auto* browse = new QPushButton(QStringLiteral("浏览…"), fileRow);
    tag(browse, "command");
    vg::ui::fluent_detail::setLineIcon(*browse, QStringLiteral("folder-open"));
    browse->setAutoDefault(false);
    fileLayout->addWidget(path_, 1);
    fileLayout->addWidget(browse);
    auto* pathLabel = new QLabel(QStringLiteral("文件"), fileCard);
    pathLabel->setBuddy(path_);
    source->addRow(pathLabel, fileRow);

    kind_ = new vg::ui::ParameterComboBox(this);
    kind_->setObjectName(QStringLiteral("rawImportKind"));
    kind_->addItem(QStringLiteral("体数据"), 0);
    kind_->addItem(QStringLiteral("投影图"), 1);
    kind_->setCurrentIndex(kind_->findData(initialKind));
    source->addRow(QStringLiteral("加载类型"), kind_);
    filenameHint_ = heading(fileCard, {}, "caption");
    filenameHint_->setObjectName(QStringLiteral("filenameHint"));
    source->addRow(filenameHint_);
    body->addWidget(fileCard);

    const auto [rawCard, form] = makeCard(QStringLiteral("RAW 文件布局"));
    rawLayoutCard_ = rawCard;
    const auto [spacingCard, spacingForm] = makeCard(QStringLiteral("物理间距"));
    spacingCard_ = spacingCard;
    spacingForm_ = spacingForm;
    spacingCard_->setObjectName(QStringLiteral("rawImportSpacingCard"));
    auto* settings = new QHBoxLayout;
    settings->setContentsMargins(0, 0, 0, 0);
    settings->setSpacing(16);
    settings->addWidget(rawCard, 1, Qt::AlignTop);
    settings->addWidget(spacingCard, 1, Qt::AlignTop);
    body->addLayout(settings);
    body->addStretch();

    auto makeDimension = [this](int value) {
        auto* spin = new vg::ui::ParameterSpinBox(this);
        spin->setRange(1, 100000);
        spin->setValue(value);
        spin->setKeyboardTracking(false);
        return spin;
    };
    width_ = makeDimension(1);
    height_ = makeDimension(1);
    depth_ = makeDimension(1);
    vg::ui::addNumberRow(*form, QStringLiteral("宽度"), width_, QStringLiteral("px"));
    vg::ui::addNumberRow(*form, QStringLiteral("高度"), height_, QStringLiteral("px"));
    depthLabel_ = new QLabel(this);
    depthLabel_->setBuddy(depth_);
    form->addRow(depthLabel_, depth_);

    headerOffset_ = new vg::ui::ParameterSpinBox(this);
    headerOffset_->setRange(0, std::numeric_limits<int>::max());
    headerOffset_->setValue(0);
    vg::ui::addNumberRow(*form, QStringLiteral("文件头偏移"), headerOffset_, QStringLiteral("B"));
    frameOffset_ = new vg::ui::ParameterSpinBox(this);
    frameOffset_->setRange(0, std::numeric_limits<int>::max());
    frameOffset_->setValue(0);
    vg::ui::addNumberRow(*form, QStringLiteral("帧间偏移"), frameOffset_, QStringLiteral("B"));

    scalarType_ = new vg::ui::ParameterComboBox(this);
    scalarType_->addItem(QStringLiteral("UInt8"), static_cast<int>(RawScalarType::UInt8));
    scalarType_->addItem(QStringLiteral("Int8"), static_cast<int>(RawScalarType::Int8));
    scalarType_->addItem(QStringLiteral("UInt16"), static_cast<int>(RawScalarType::UInt16));
    scalarType_->addItem(QStringLiteral("Int16"), static_cast<int>(RawScalarType::Int16));
    scalarType_->addItem(QStringLiteral("Float32"), static_cast<int>(RawScalarType::Float32));
    scalarType_->addItem(QStringLiteral("Float16"), static_cast<int>(RawScalarType::Float16));
    scalarType_->setObjectName(QStringLiteral("rawImportScalarType"));
    form->addRow(QStringLiteral("数据类型"), scalarType_);
    byteOrder_ = new vg::ui::ParameterComboBox(this);
    byteOrder_->addItem(QStringLiteral("小端序"), false);
    byteOrder_->addItem(QStringLiteral("大端序"), true);
    form->addRow(QStringLiteral("字节序"), byteOrder_);

    const auto addSpacing = [spacingCard, spacingForm](const char* name, const QString& caption) {
        auto* field = new vg::ui::ParameterDoubleSpinBox(spacingCard);
        field->setObjectName(QString::fromLatin1(name));
        field->setDecimals(6);
        field->setRange(0.000001, 100000.0);
        field->setValue(1.0);
        field->setKeyboardTracking(false);
        vg::ui::addNumberRow(*spacingForm, caption, field, QStringLiteral("mm"));
        return field;
    };
    volumeSpacing_ = {addSpacing("rawVolumeSpacingX", QStringLiteral("体素 X 间距")),
                      addSpacing("rawVolumeSpacingY", QStringLiteral("体素 Y 间距")),
                      addSpacing("rawVolumeSpacingZ", QStringLiteral("体素 Z 间距"))};
    // Keep the existing TIFF projection controls, but never reuse a volume's XYZ draft for them.
    tiffProjectionSpacing_ = {addSpacing("tiffProjectionSpacingX", QStringLiteral("探测器列间距")),
                              addSpacing("tiffProjectionSpacingY", QStringLiteral("探测器行间距"))};

    auto* footer = new QFrame(this);
    tag(footer, "footer");
    auto* footerLayout = new QVBoxLayout(footer);
    footerLayout->setContentsMargins(0, 8, 0, 0);
    footerLayout->setSpacing(8);
    inputError_ = heading(footer, {}, "caption");
    inputError_->setObjectName(QStringLiteral("rawImportInputError"));
    inputError_->hide();
    footerLayout->addWidget(inputError_);

    auto* actions = new QHBoxLayout;
    actions->setSpacing(8);
    actions->addStretch();
    auto* cancel = new QPushButton(QStringLiteral("取消"), footer);
    auto* load = new QPushButton(QStringLiteral("加载"), footer);
    load->setObjectName(QStringLiteral("acceptRawImport"));
    load->setProperty("vgPrimaryAction", true);
    vg::ui::fluent_detail::setLineIcon(*load, QStringLiteral("file-import"));
    load->setDefault(true);
    actions->addWidget(cancel);
    actions->addWidget(load);
    footerLayout->addLayout(actions);
    root->addWidget(footer);

    connect(browse, &QPushButton::clicked, this, [this] { chooseFile(); });
    connect(path_, &QLineEdit::editingFinished, this, [this] { updateFilenameDimensions(); });
    connect(path_, &QLineEdit::textChanged, this, [this] { updateFormatInputs(); });
    auto updateKindLabels = [this](int) {
        depthLabel_->setText(isProjection() ? QStringLiteral("投影帧数") : QStringLiteral("体数据深度（层）"));
        depth_->setAccessibleName(depthLabel_->text());
        updateFormatInputs();
    };
    connect(kind_, &QComboBox::currentIndexChanged, this, updateKindLabels);
    connect(cancel, &QPushButton::clicked, this, &QDialog::reject);
    connect(load, &QPushButton::clicked, this, &RawImportDialog::accept);

    if (!initialPath.isEmpty()) {
        // A prefilled RAW path is not layout metadata. Leave its dimensions
        // blank unless the filename explicitly supplies them.
        if (!isTiffPath(initialPath)) {
            for (auto* field : {width_, height_, depth_})
                static_cast<vg::ui::ParameterSpinBox*>(field)->setDraftText({});
        }
        path_->setText(initialPath);
    }
    updateKindLabels(kind_->currentIndex());
    updateFilenameDimensions();
}

void RawImportDialog::updateFormatInputs() {
    const bool raw = !isTiffPath(path_->text().trimmed());
    const bool projection = isProjection();
    rawLayoutCard_->setVisible(raw);
    for (QWidget* field : std::array<QWidget*, 7>{width_, height_, depth_, headerOffset_, frameOffset_, scalarType_, byteOrder_})
        field->setEnabled(raw);
    const auto showSpacing = [this](const auto& fields, bool visible) {
        for (auto* field : fields) {
            field->setEnabled(visible);
            spacingForm_->setRowVisible(field->parentWidget(), visible);
        }
    };
    showSpacing(volumeSpacing_, !projection);
    showSpacing(tiffProjectionSpacing_, projection && !raw);
    spacingCard_->setVisible(!projection || !raw);
}

void RawImportDialog::accept() {
    updateFilenameDimensions();
    QWidget* first = nullptr;
    QString message;
    const auto path = path_->text().trimmed();
    const bool pathMissing = path.isEmpty();
    vg::ui::setInputInvalid(*path_, pathMissing);
    if (pathMissing) { first = path_; message = QStringLiteral("请选择一个 RAW 或 TIFF 数据文件。"); }
    const bool tiff = isTiffPath(path);
    if (!pathMissing && !tiff && isInteger32Alias(rawScalarAlias(path))) {
        first = path_;
        message = integer32ImportError();
        vg::ui::setInputInvalid(*path_, true);
    }
    const auto checkField = [&](QAbstractSpinBox* field) {
        const auto error = vg::ui::numberInputError(*field);
        if (!first && !error.isEmpty()) { first = field; message = error; }
    };
    if (!tiff) for (auto* field : {width_, height_, depth_, headerOffset_, frameOffset_}) checkField(field);
    if (!isProjection()) for (auto* field : volumeSpacing_) checkField(field);
    else if (tiff) for (auto* field : tiffProjectionSpacing_) checkField(field);
    if (first) {
        inputError_->setText(message);
        inputError_->show();
        scroll_->ensureWidgetVisible(first);
        first->setFocus(Qt::OtherFocusReason);
        return;
    }
    QDialog::accept();
}

bool RawImportDialog::isProjection() const {
    return kind_->currentData().toInt() == 1;
}

vg::app::AppVolumeLoadJob::Request RawImportDialog::loadRequest() const {
    using Job = vg::app::AppVolumeLoadJob;
    Job::Request request;
    const auto path = path_->text().trimmed();
    if (path.isEmpty()) return {};
    const bool tiff = isTiffPath(path);
    if (!tiff && isInteger32Alias(rawScalarAlias(path))) return {};
    const bool projection = isProjection();
    const auto acceptable = [](const auto& fields) {
        for (const auto* field : fields) if (!field->hasAcceptableInput()) return false;
        return true;
    };
    if ((!tiff && (!width_->hasAcceptableInput() || !height_->hasAcceptableInput() || !depth_->hasAcceptableInput() ||
                   !headerOffset_->hasAcceptableInput() || !frameOffset_->hasAcceptableInput())) ||
        (!projection && !acceptable(volumeSpacing_)) || (projection && tiff && !acceptable(tiffProjectionSpacing_))) return {};
    request.path = QFileInfo(path).absoluteFilePath();
    request.format = tiff ? Job::Format::Tiff : Job::Format::Raw;
    const auto integer = [](const QSpinBox* field) { return static_cast<const vg::ui::ParameterSpinBox*>(field)->enteredValue(); };
    const auto real = [](const QDoubleSpinBox* field) { return static_cast<const vg::ui::ParameterDoubleSpinBox*>(field)->enteredValue(); };
    if (!tiff) {
        request.width = static_cast<std::uint32_t>(integer(width_));
        request.height = static_cast<std::uint32_t>(integer(height_));
        request.depth = static_cast<std::uint32_t>(integer(depth_));
        request.type = static_cast<RawScalarType>(scalarType_->currentData().toInt());
        request.sourceBigEndian = byteOrder_->currentData().toBool();
        request.headerOffset = static_cast<std::uint64_t>(integer(headerOffset_));
        request.frameOffset = static_cast<std::uint64_t>(integer(frameOffset_));
    }
    if (!projection) {
        request.spacingX = real(volumeSpacing_[0]);
        request.spacingY = real(volumeSpacing_[1]);
        request.spacingZ = real(volumeSpacing_[2]);
    } else if (tiff) {
        request.spacingX = real(tiffProjectionSpacing_[0]);
        request.spacingY = real(tiffProjectionSpacing_[1]);
    }
    // A RAW projection keeps Request's (1,1,1) defaults: the preview uses a
    // unitless square-pixel ratio, not a measured pitch or an FDK input.
    return request;
}

bool RawImportDialog::loadData(RawVolumeData* output, QString* errorMessage) const {
    if (!output) {
        if (errorMessage) *errorMessage = QStringLiteral("输出数据对象无效。");
        return false;
    }
    const auto request = loadRequest();
    if (request.path.isEmpty()) {
        if (errorMessage) *errorMessage = QStringLiteral("请填写完整的导入参数。");
        return false;
    }
    const auto rejectStack = [errorMessage] {
        if (errorMessage) *errorMessage = QStringLiteral("明场必须是单帧 UInt16 图像。");
        return false;
    };
    if (request.format == vg::app::AppVolumeLoadJob::Format::Tiff) {
        RawVolumeMetadata metadata;
        if (ProbeTiffVolume(request.path, &metadata, errorMessage) != RawVolumeReadStatus::Success)
            return false;
        if (metadata.depth != 1 || metadata.type != RawScalarType::UInt16) return rejectStack();

        // The file is reopened for decoding. Abort before allocating if a
        // replacement increased/changed the payload since the single-page probe.
        bool changed = false;
        RawVolumeReadControl control;
        control.onProgress = [&](std::uint64_t done, std::uint64_t total) noexcept {
            if (done == 0) changed = total != metadata.payloadBytes;
        };
        control.isCancelled = [&] { return changed; };
        if (ReadTiffVolume(request.path, output, errorMessage, control) != RawVolumeReadStatus::Success) {
            if (changed && errorMessage) *errorMessage = QStringLiteral("明场 TIFF 在预检后发生变化。");
            return false;
        }
    } else {
        if (request.depth != 1 || request.type != RawScalarType::UInt16) return rejectStack();
        if (!LoadRawVolume(request.path, request.width, request.height, request.depth, request.type,
                           request.sourceBigEndian, request.headerOffset, request.frameOffset,
                           output, errorMessage)) return false;
    }
    output->spacingX = request.spacingX;
    output->spacingY = request.spacingY;
    output->spacingZ = request.spacingZ;
    return true;
}

void RawImportDialog::chooseFile() {
    const QPointer<RawImportDialog> guard(this);
    const QString selected = QFileDialog::getOpenFileName(this, QStringLiteral("选择 RAW / TIFF 数据文件"),
        path_->text(), QStringLiteral("数据文件 (*.raw *.tif *.tiff);;RAW (*.raw);;TIFF (*.tif *.tiff);;所有文件 (*.*)"));
    if (!guard || selected.isEmpty()) return;
    path_->setText(selected);
    updateFilenameDimensions();
}

void RawImportDialog::updateFilenameDimensions() {
    const auto path = path_->text().trimmed();
    if (path == lastInferredPath_ && !filenameHint_->text().isEmpty()) return;
    lastInferredPath_ = path;
    if (isTiffPath(path)) {
        filenameHint_->setText(QStringLiteral("TIFF 的尺寸、数据类型和页数由文件元数据确定。"));
        return;
    }
    const QString name = QFileInfo(path).completeBaseName();
    const auto alias = rawScalarAlias(path);
    QString scalarHint;
    if (isInteger32Alias(alias)) {
        scalarHint = integer32ImportError();
    } else if (!alias.isEmpty()) {
        RawScalarType inferred = RawScalarType::UInt16;
        if (alias == QStringLiteral("unsigned8") || alias == QStringLiteral("uint8") || alias == QStringLiteral("u8") || alias == QStringLiteral("byte"))
            inferred = RawScalarType::UInt8;
        else if (alias == QStringLiteral("signed8") || alias == QStringLiteral("int8") || alias == QStringLiteral("s8") ||
                 alias == QStringLiteral("i8") || alias == QStringLiteral("sbyte"))
            inferred = RawScalarType::Int8;
        else if (alias == QStringLiteral("signed16") || alias == QStringLiteral("int16") || alias == QStringLiteral("s16") ||
                 alias == QStringLiteral("i16") || alias == QStringLiteral("short"))
            inferred = RawScalarType::Int16;
        else if (alias == QStringLiteral("unsigned16") || alias == QStringLiteral("uint16") || alias == QStringLiteral("u16") ||
                 alias == QStringLiteral("ushort"))
            inferred = RawScalarType::UInt16;
        else if (alias == QStringLiteral("float32") || alias == QStringLiteral("f32") ||
                 alias == QStringLiteral("single") || alias == QStringLiteral("float"))
            inferred = RawScalarType::Float32;
        const int index = scalarType_->findData(static_cast<int>(inferred));
        if (index >= 0) scalarType_->setCurrentIndex(index);
        scalarHint = QStringLiteral("文件名提示数据类型：%1。请核对。").arg(scalarType_->currentText());
    }
    static const QRegularExpression threeDimensions(QStringLiteral(R"((\d+)[xX](\d+)[xX](\d+))"));
    static const QRegularExpression twoDimensions(QStringLiteral(R"((\d+)[xX](\d+))"));
    auto match = threeDimensions.match(name);
    const bool hasDepth = match.hasMatch();
    if (!hasDepth) match = twoDimensions.match(name);

    const auto w = match.captured(1), h = match.captured(2);
    const auto d = hasDepth ? match.captured(3) : QString();
    const auto positive = [](const QString& text) { return text.count(u'0') != text.size(); };
    if (match.hasMatch() && positive(w) && positive(h) && (!hasDepth || positive(d))) {
        const auto infer = [](QSpinBox* field, const QString& text) {
            bool fits = false;
            const int value = text.toInt(&fits);
            if (fits && value >= field->minimum() && value <= field->maximum()) field->setValue(value);
            else static_cast<vg::ui::ParameterSpinBox*>(field)->setDraftText(text);
        };
        infer(width_, w);
        infer(height_, h);
        if (hasDepth) infer(depth_, d);
        const auto dimensionsHint = hasDepth
            ? QStringLiteral("文件名提供尺寸：%1 × %2 × %3。请核对尺寸、数据类型、字节序和偏移。")
                  .arg(w, h, d)
            : QStringLiteral("文件名仅提供尺寸：%1 × %2。请填写层数或帧数，并核对数据类型、字节序和偏移。")
                  .arg(w, h);
        filenameHint_->setText(scalarHint.isEmpty() ? dimensionsHint : scalarHint + QLatin1Char(' ') + dimensionsHint);
        return;
    }
    if (!scalarHint.isEmpty()) {
        filenameHint_->setText(scalarHint + QStringLiteral(" RAW 布局不能自动识别。请填写尺寸，并核对数据类型、字节序和偏移。"));
        return;
    }
    filenameHint_->setText(QStringLiteral("RAW 布局不能自动识别。请填写尺寸，并核对数据类型、字节序和偏移。"));
}
