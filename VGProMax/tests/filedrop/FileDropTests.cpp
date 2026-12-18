#include "../../ui/import/FileDropRouter.h"
#include "../../ui/import/RawImportDialog.h"

#include <QComboBox>
#include <QGridLayout>
#include <QLabel>
#include <QLineEdit>
#include <QMainWindow>
#include <QPushButton>
#include <QSpinBox>
#include <QTabWidget>
#include <QTemporaryDir>
#include <QVBoxLayout>
#include <QtTest/QTest>
#include <tiffio.h>

#include <array>
#include <chrono>
#include <iostream>
#include <memory>
#include <stdexcept>

namespace {
using Router = vg::ui::FileDropRouter;
using Kind = Router::Kind;
using Job = vg::app::AppVolumeLoadJob;
using Phase = Job::Phase;
using namespace std::chrono_literals;

#define CHECK(expr) do { if (!(expr)) throw std::runtime_error(#expr); } while (false)

// Sends the same input to the top-level Qt window with and without the router;
// Qt itself chooses the QWidget/embedded-container target from this position.
bool dropAt(QWindow& receiver, const QPoint& point, const QList<QUrl>& urls,
            Qt::DropActions actions = Qt::CopyAction) {
    QMimeData mime;
    mime.setUrls(urls);
    QDragEnterEvent enter(QPointF(point), actions, &mime, Qt::LeftButton, Qt::NoModifier);
    QApplication::sendEvent(&receiver, &enter);
    if (!enter.isAccepted()) return false;
    QDragMoveEvent move(QPointF(point), actions, &mime, Qt::LeftButton, Qt::NoModifier);
    // QGuiApplicationPrivate::processDrag carries the accepted enter action.
    move.setDropAction(enter.dropAction());
    move.accept();
    QApplication::sendEvent(&receiver, &move);
    if (!move.isAccepted()) {
        QDragLeaveEvent leave;
        QApplication::sendEvent(&receiver, &leave);
        return false;
    }
    QDropEvent drop(point, actions, &mime, Qt::LeftButton, Qt::NoModifier);
    QApplication::sendEvent(&receiver, &drop);
    CHECK(!drop.isAccepted() || drop.dropAction() == Qt::CopyAction);
    return drop.isAccepted();
}

class Workspace final : public QMainWindow {
public:
    Workspace() {
        resize(660, 440);
        setAcceptDrops(true);
        auto* body = new QWidget;
        auto* layout = new QGridLayout(body);
        tabs = new QTabWidget;
        auto* volume = new QWidget;
        auto* grid = new QGridLayout(volume);
        for (int i = 0; i < 4; ++i) grid->addWidget(makeCanvas(i, volume), i / 2, i % 2);
        tabs->addTab(volume, QStringLiteral("体数据"));
        tabs->addTab(makeCanvas(4, tabs), QStringLiteral("投影"));
        auto* sidebar = new QWidget;
        auto* sideLayout = new QVBoxLayout(sidebar);
        edit = new QLineEdit(QStringLiteral("not a file importer"));
        sideLayout->addWidget(edit);
        sideLayout->addStretch();
        layout->addWidget(tabs, 0, 0);
        layout->addWidget(sidebar, 0, 1);
        blank = new QWidget;
        blank->setFixedHeight(40);
        layout->addWidget(blank, 1, 0, 1, 2);
        setCentralWidget(body);
    }

    void installRouter() {
        auto* router = new Router(*this,
            [&] { return tabs->currentIndex() == 1 || reconMode ? Kind::Projection : Kind::Volume; },
            [&] { return !busy && !dialog; },
            [&](Kind kind, const QString& path) {
                ++openCount;
                dialog = std::make_unique<RawImportDialog>(this, path, static_cast<int>(kind));
                dialog->open();
            },
            [&](const QString& text) { message = text; });
        for (std::size_t i = 0; i < canvases.size(); ++i)
            router->addCanvas(*canvases[i], i == 4 ? Kind::Projection : Kind::Volume);
    }

    bool at(QWidget& target, const QList<QUrl>& urls, Qt::DropActions actions = Qt::CopyAction) {
        return dropAt(*windowHandle(), windowHandle()->mapFromGlobal(target.mapToGlobal(target.rect().center())),
                      urls, actions);
    }

    bool canvasCenter(int index, const QList<QUrl>& urls) {
        auto* canvas = canvases[index];
        CHECK(canvas->isVisible() && canvas->handle());
        const auto point = canvas->mapToGlobal(QRect(QPoint{}, canvas->size()).center());
        return dropAt(*windowHandle(), windowHandle()->mapFromGlobal(point), urls);
    }

    void checkDialog(Kind kind, const QString& path) const {
        CHECK(dialog && dialog->isVisible());
        CHECK(dialog->findChild<QLineEdit*>(QStringLiteral("rawImportPath"))->text() == path);
        CHECK(dialog->isProjection() == (kind == Kind::Projection));
        CHECK(dialog->result() != QDialog::Accepted);
    }

    void cancelDialog() {
        CHECK(dialog);
        dialog->reject();
        CHECK(dialog->result() == QDialog::Rejected);
        dialog.reset();
        QTest::qWait(1ms);
    }

    QTabWidget* tabs;
    QLineEdit* edit;
    QWidget* blank;
    std::array<QWindow*, 5> canvases{};
    std::unique_ptr<RawImportDialog> dialog;
    QString message;
    int openCount = 0;
    int baselineCount = 0;
    bool busy = false;
    bool reconMode = false;

protected:
    void dragEnterEvent(QDragEnterEvent* event) override {
        if (event->mimeData()->hasUrls()) event->acceptProposedAction();
    }
    void dropEvent(QDropEvent* event) override {
        if (event->mimeData()->hasUrls()) {
            ++baselineCount;
            event->acceptProposedAction();
        }
    }

private:
    QWidget* makeCanvas(int index, QWidget* parent) {
        canvases[index] = new QWindow;
        auto* wrapper = QWidget::createWindowContainer(canvases[index], parent);
        wrapper->setMinimumSize(135, 100);
        return wrapper;
    }
};

void writeBytes(const QString& path, const QByteArray& bytes) {
    QFile file(path);
    CHECK(file.open(QIODevice::WriteOnly) && file.write(bytes) == bytes.size());
}

void writeTiff(const QString& path) {
    const std::unique_ptr<TIFF, decltype(&TIFFClose)> tiff(TIFFOpenW(path.toStdWString().c_str(), "w"), TIFFClose);
    CHECK(tiff);
    for (auto range : {std::array<char, 3>{'A', 'B', 'C'}, std::array<char, 3>{'D', 'E', 'F'}}) {
        CHECK(TIFFSetField(tiff.get(), TIFFTAG_IMAGEWIDTH, 3u));
        CHECK(TIFFSetField(tiff.get(), TIFFTAG_IMAGELENGTH, 1u));
        CHECK(TIFFSetField(tiff.get(), TIFFTAG_BITSPERSAMPLE, 8));
        CHECK(TIFFSetField(tiff.get(), TIFFTAG_SAMPLESPERPIXEL, 1));
        CHECK(TIFFSetField(tiff.get(), TIFFTAG_PHOTOMETRIC, PHOTOMETRIC_MINISBLACK));
        CHECK(TIFFSetField(tiff.get(), TIFFTAG_PLANARCONFIG, PLANARCONFIG_CONTIG));
        CHECK(TIFFSetField(tiff.get(), TIFFTAG_ROWSPERSTRIP, 1u));
        CHECK(TIFFWriteScanline(tiff.get(), range.data(), 0, 0) == 1);
        CHECK(TIFFWriteDirectory(tiff.get()));
    }
}

Job::Snapshot waitFor(Job& job, Job::Token token, Phase phase) {
    for (int i = 0; i < 1000; ++i) {
        const auto state = job.snapshot();
        CHECK(state.token == token);
        if (state.phase == phase) return state;
        CHECK(state.phase != Phase::Failed && state.phase != Phase::Cancelled && state.phase != Phase::Ready);
        QTest::qWait(5ms);
    }
    throw std::runtime_error("import timed out");
}

Job::Request acceptOptions(Workspace& ui) {
    ui.dialog->findChild<QPushButton*>(QStringLiteral("acceptRawImport"))->click();
    CHECK(ui.dialog->result() == QDialog::Accepted);
    auto request = ui.dialog->loadRequest();
    request.target = ui.dialog->isProjection() ? Job::Target::Projection : Job::Target::Volume;
    ui.dialog.reset();
    return request;
}

void test(const QTemporaryDir& dir) {
    struct ScalarAliasCase {
        const char* name;
        RawScalarType type;
    };
    const ScalarAliasCase aliases[] = {
        {"scan_U8.raw", RawScalarType::UInt8}, {"scan_signed8.RAW", RawScalarType::Int8},
        {"scan_U16.raw", RawScalarType::UInt16}, {"scan_ushort.RAW", RawScalarType::UInt16},
        {"scan_short.raw", RawScalarType::Int16}, {"scan_s16.raw", RawScalarType::Int16},
        {"scan_F32.RAW", RawScalarType::Float32},
        {"scan_single.raw", RawScalarType::Float32}, {"scanuint32data.raw", RawScalarType::UInt8}
    };
    for (const auto& testCase : aliases) {
        RawImportDialog dialog(nullptr, QString::fromLatin1(testCase.name));
        const auto* scalar = dialog.findChild<QComboBox*>(QStringLiteral("rawImportScalarType"));
        CHECK(scalar && scalar->count() == 6);
        CHECK(scalar->findData(static_cast<int>(RawScalarType::UInt32)) == -1);
        CHECK(scalar->findData(static_cast<int>(RawScalarType::Int32)) == -1);
        CHECK(scalar->findData(static_cast<int>(RawScalarType::Float16)) != -1);
        if (static_cast<RawScalarType>(scalar->currentData().toInt()) != testCase.type)
            throw std::runtime_error(std::string(testCase.name) + ":" + std::to_string(scalar->currentData().toInt()));
    }
    for (const auto* name : {"scan_unsigned32_2x1x1.RAW", "scan_int32_2x1x1.raw"}) {
        RawImportDialog dialog(nullptr, QString::fromLatin1(name));
        CHECK(dialog.loadRequest().path.isEmpty());
        const auto* hint = dialog.findChild<QLabel*>(QStringLiteral("filenameHint"));
        CHECK(hint && hint->text().contains(QStringLiteral("32 位整数")));
        auto* load = dialog.findChild<QPushButton*>(QStringLiteral("acceptRawImport"));
        CHECK(load);
        load->click();
        CHECK(dialog.result() != QDialog::Accepted);
    }
    RawImportDialog combined(nullptr, QStringLiteral("scan_U16_3x2x4.raw"));
    const auto combinedRequest = combined.loadRequest();
    CHECK(combinedRequest.type == RawScalarType::UInt16 && combinedRequest.width == 3 &&
          combinedRequest.height == 2 && combinedRequest.depth == 4);

    const auto raw = dir.filePath(QStringLiteral("体数据-2x2x2.RaW"));
    const auto aliasedRaw = dir.filePath(QStringLiteral("scan_U16_1x1x1.RAW"));
    const auto oneVoxel = dir.filePath(QStringLiteral("一体素-1x1x1.RaW"));
    const auto tiff = dir.filePath(QStringLiteral("投影-多页.TiFf"));
    const auto unknown = dir.filePath(QStringLiteral("未知布局.RAW"));
    const auto twoDimensions = dir.filePath(QStringLiteral("只标宽高-2x2.RaW"));
    const auto badTiff = dir.filePath(QStringLiteral("坏文件.TIF"));
    const auto unsupported = dir.filePath(QStringLiteral("其他文件.txt"));
    const auto missing = dir.filePath(QStringLiteral("不存在.RAW"));
    const QByteArray bytes = QByteArray::fromHex("01027fff02050880");
    writeBytes(raw, bytes);
    writeBytes(aliasedRaw, QByteArray::fromHex("1234"));
    writeBytes(oneVoxel, bytes.first(1));
    writeBytes(unknown, bytes);
    writeBytes(twoDimensions, bytes);
    writeBytes(badTiff, "not a tiff");
    writeBytes(unsupported, "text");
    writeTiff(tiff);
    const QList<QUrl> rawUrls{QUrl::fromLocalFile(raw)};
    const QList<QUrl> aliasedRawUrls{QUrl::fromLocalFile(aliasedRaw)};
    const QList<QUrl> tiffUrls{QUrl::fromLocalFile(tiff)};

    Workspace ui;
    ui.show();
    QTest::qWait(25ms);
    CHECK(ui.at(*ui.blank, rawUrls) && ui.baselineCount == 1);
    for (int i = 0; i < 4; ++i) (void)ui.canvasCenter(i, rawUrls);
    ui.tabs->setCurrentIndex(1);
    QTest::qWait(5ms);
    (void)ui.canvasCenter(4, tiffUrls);
    CHECK(ui.baselineCount == 1); // None of the five container centers reached the old handler.
    std::cout << "Baseline: client blank routes; all five embedded centers bypass the root handler.\n";

    ui.installRouter();
    CHECK(ui.canvasCenter(4, tiffUrls));
    QTest::qWait(5ms);
    ui.checkDialog(Kind::Projection, tiff);
    auto tiffRequest = acceptOptions(ui);
    CHECK(tiffRequest.format == Job::Format::Tiff && tiffRequest.target == Job::Target::Projection);
    ui.tabs->setCurrentIndex(0);
    CHECK(ui.at(*ui.blank, aliasedRawUrls));
    QTest::qWait(5ms);
    ui.checkDialog(Kind::Volume, aliasedRaw);
    const auto aliasedRequest = ui.dialog->loadRequest();
    CHECK(aliasedRequest.type == RawScalarType::UInt16 && aliasedRequest.width == 1 &&
          aliasedRequest.height == 1 && aliasedRequest.depth == 1);
    ui.cancelDialog();
    ui.reconMode = true;
    QTest::qWait(5ms);
    for (int i = 0; i < 4; ++i) {
        CHECK(ui.canvasCenter(i, rawUrls));
        QTest::qWait(5ms);
        ui.checkDialog(Kind::Volume, raw);
        ui.cancelDialog();
    }
    CHECK(ui.at(*ui.edit, rawUrls));
    QTest::qWait(5ms);
    ui.checkDialog(Kind::Projection, raw);
    CHECK(ui.edit->text() == QStringLiteral("not a file importer"));
    ui.cancelDialog();

    // Direct child-QWindow delivery, and a second delivery before the queued open.
    const int before = ui.openCount;
    const QPoint center = QRect(QPoint{}, ui.canvases[0]->size()).center();
    CHECK(dropAt(*ui.canvases[0], center, rawUrls));
    CHECK(!ui.canvasCenter(0, rawUrls));
    QTest::qWait(5ms);
    CHECK(ui.openCount == before + 1 && ui.baselineCount == 1);
    ui.checkDialog(Kind::Volume, raw);
    auto rawRequest = acceptOptions(ui);
    CHECK(rawRequest.format == Job::Format::Raw && rawRequest.target == Job::Target::Volume);

    ui.reconMode = false;
    for (const auto& notKnown : {unknown, twoDimensions}) {
        CHECK(ui.at(*ui.blank, {QUrl::fromLocalFile(notKnown)}));
        QTest::qWait(5ms);
        ui.checkDialog(Kind::Volume, notKnown);
        CHECK(ui.dialog->loadRequest().path.isEmpty());
        ui.dialog->findChild<QPushButton*>(QStringLiteral("acceptRawImport"))->click();
        CHECK(ui.dialog->isVisible() && ui.dialog->result() != QDialog::Accepted);
        ui.cancelDialog();
    }
    CHECK(ui.at(*ui.blank, {QUrl::fromLocalFile(oneVoxel)}));
    QTest::qWait(5ms);
    ui.checkDialog(Kind::Volume, oneVoxel);
    auto* kind = ui.dialog->findChild<QComboBox*>(QStringLiteral("rawImportKind"));
    kind->setCurrentIndex(kind->findData(static_cast<int>(Kind::Projection)));
    const auto oneRequest = acceptOptions(ui);
    CHECK(oneRequest.target == Job::Target::Projection &&
          oneRequest.width == 1 && oneRequest.height == 1 && oneRequest.depth == 1);

    const int invalidBase = ui.openCount;
    for (const auto& urls : {QList<QUrl>{QUrl::fromLocalFile(unsupported)}, QList<QUrl>{QUrl::fromLocalFile(missing)},
                            QList<QUrl>{rawUrls.constFirst(), tiffUrls.constFirst()},
                            QList<QUrl>{rawUrls.constFirst(), QUrl::fromLocalFile(unsupported)},
                            QList<QUrl>{QUrl(QStringLiteral("https://example.invalid/example.raw"))}}) {
        ui.message.clear();
        CHECK(!ui.at(*ui.blank, urls));
        CHECK(!ui.message.isEmpty());
    }
    CHECK(!ui.at(*ui.blank, rawUrls, Qt::MoveAction));
    ui.busy = true;
    CHECK(!ui.canvasCenter(1, rawUrls) && ui.message.contains(QStringLiteral("重建")));
    ui.busy = false;
    CHECK(ui.canvasCenter(2, rawUrls));
    ui.busy = true; // Became busy between delivery and the queued open.
    QTest::qWait(5ms);
    CHECK(!ui.dialog && ui.openCount == invalidBase);
    ui.busy = false;

    CHECK(ui.at(*ui.blank, {QUrl::fromLocalFile(badTiff)}));
    QTest::qWait(5ms);
    auto badRequest = acceptOptions(ui);
    Job job;
    auto token = job.start(badRequest);
    CHECK(token && !waitFor(job, token, Phase::Failed).error.isEmpty());
    CHECK(!job.confirmRetired(token));

    token = job.start(rawRequest);
    CHECK(token && waitFor(job, token, Phase::AwaitingRetirement).volumeBytes == 8);
    CHECK(job.cancel(token) && !job.confirmRetired(token));

    token = job.start(rawRequest);
    CHECK(token && waitFor(job, token, Phase::AwaitingRetirement).volumeBytes == 8);
    CHECK(job.confirmRetired(token));
    const auto rawReady = waitFor(job, token, Phase::Ready);
    CHECK(rawReady.completed == 8 && rawReady.total == 8);
    RawVolumeData volume;
    CHECK(job.takeResult(token, &volume) && volume.bytes == bytes && volume.depth == 2);

    token = job.start(tiffRequest);
    CHECK(token && waitFor(job, token, Phase::AwaitingRetirement).volumeBytes == 6);
    CHECK(job.confirmRetired(token));
    const auto tiffReady = waitFor(job, token, Phase::Ready);
    CHECK(tiffReady.completed == 6 && tiffReady.total == 6);
    vg::app::AppProjectionInput::Ptr projection;
    CHECK(job.takeProjectionResult(token, &projection) && projection->depth() == 2);
    CHECK(QByteArrayView(projection->frame(0).data(), 3) == QByteArrayView("ABC"));
    CHECK(QByteArrayView(projection->frame(1).data(), 3) == QByteArrayView("DEF"));
    CHECK(volume.bytes == bytes);
    std::cout << "Router: all five centers, client blank and sidebar; RAW and real 2-page TIFF decode verified.\n";
}
} // namespace

int main(int argc, char** argv) {
    const QApplication app(argc, argv);
    try {
        const QTemporaryDir dir;
        CHECK(dir.isValid());
        test(dir);
    } catch (const std::exception& e) {
        std::cerr << "FileDropTests: " << e.what() << '\n';
        return 1;
    }
    return 0;
}
