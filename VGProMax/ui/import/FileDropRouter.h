#pragma once

#include <QApplication>
#include <QDropEvent>
#include <QFileInfo>
#include <QMimeData>
#include <QPointer>
#include <QTimer>
#include <QUrl>
#include <QWidget>
#include <QWindow>

#include <functional>
#include <optional>
#include <utility>
#include <vector>

namespace vg::ui {

// One router per workspace window. Only its client widgets and explicitly
// registered QWindows participate, even when a child dialog has the same owner.
class FileDropRouter final : public QObject {
public:
    enum class Kind { Volume, Projection };

    FileDropRouter(QWidget& root, std::function<Kind()> defaultKind,
                   std::function<bool()> canBeginImport,
                   std::function<void(Kind, const QString&)> openImport,
                   std::function<void(const QString&)> report)
        : QObject(&root), root_(root), defaultKind_(std::move(defaultKind)),
          canBeginImport_(std::move(canBeginImport)), openImport_(std::move(openImport)),
          report_(std::move(report)) {
        root_.setAcceptDrops(true);
        // A client widget can claim the URL before its parent sees it (e.g.
        // a text control). Filter delivery to this workspace, not the platform.
        qApp->installEventFilter(this);
    }

    void addCanvas(QWindow& canvas, Kind kind) {
        for (auto& target : canvases_) {
            if (target.window == &canvas) {
                target.kind = kind;
                return;
            }
        }
        canvases_.push_back({&canvas, kind});
    }

protected:
    bool eventFilter(QObject* receiver, QEvent* event) override {
        const auto type = event->type();
        if (type != QEvent::DragEnter && type != QEvent::DragMove && type != QEvent::Drop)
            return false;

        // In Qt 6.12 the top-level QWidgetWindow can deliver to the widget
        // container, whereas another platform can deliver to the QWindow itself.
        const auto* widget = qobject_cast<QWidget*>(receiver);
        const bool inClient = widget && widget->window() == &root_;
        std::optional<Kind> kind;
        if (!inClient) {
            for (const auto& target : canvases_) {
                if (target.window && target.window.data() == receiver) {
                    kind = target.kind;
                    break;
                }
            }
            if (!kind) return false;
        }

        auto* drop = static_cast<QDropEvent*>(event);
        if (!drop->mimeData() || !drop->mimeData()->hasUrls()) return false;
        drop->ignore();
        if (!drop->possibleActions().testFlag(Qt::CopyAction)) return true;
        if (type != QEvent::Drop) {
            // Keep the URL gesture routed here until Drop, where rejected drops
            // can show one actionable explanation without prompting on hover.
            acceptCopy(*drop);
            return true;
        }

        if (opening_) return true;
        if (!canBeginImport_()) {
            reportBusy();
            return true;
        }
        const auto urls = drop->mimeData()->urls();
        if (urls.size() != 1) {
            report_(QStringLiteral("请一次拖入一个本地 RAW 或 TIFF 文件；不支持多文件序列。"));
            return true;
        }
        if (!urls.constFirst().isLocalFile()) {
            report_(QStringLiteral("请拖入本地 RAW 或 TIFF 文件，不支持网页链接。"));
            return true;
        }
        const QFileInfo file(urls.constFirst().toLocalFile());
        const auto suffix = file.suffix().toLower();
        if (suffix != QStringLiteral("raw") && suffix != QStringLiteral("tif") && suffix != QStringLiteral("tiff")) {
            report_(QStringLiteral("当前仅支持 RAW、TIF 和 TIFF 文件。"));
            return true;
        }
        if (!file.isFile()) {
            report_(QStringLiteral("拖入的文件不存在或不是普通文件。"));
            return true;
        }

        if (inClient) {
            const QPoint global = widget->mapToGlobal(drop->position().toPoint());
            for (const auto& target : canvases_) {
                const auto* canvas = target.window.data();
                if (canvas && canvas->isVisible() &&
                    QRect(QPoint{}, canvas->size()).contains(canvas->mapFromGlobal(global))) {
                    kind = target.kind;
                    break;
                }
            }
        }
        const Kind initialKind = kind ? *kind : defaultKind_();
        opening_ = true;
        // Leave Qt/platform drag delivery before opening a modal import page.
        // Carry only the path/intent and drop it if this workspace has closed.
        QTimer::singleShot(0, this, [this, initialKind, path = file.absoluteFilePath()] {
            opening_ = false;
            if (!canBeginImport_()) {
                reportBusy();
                return;
            }
            openImport_(initialKind, path);
        });
        acceptCopy(*drop);
        return true;
    }

private:
    static void acceptCopy(QDropEvent& event) {
        event.setDropAction(Qt::CopyAction);
        event.accept();
    }

    void reportBusy() const {
        report_(QStringLiteral("请等待当前导入或重建结束。"));
    }

    struct Canvas {
        QPointer<QWindow> window;
        Kind kind;
    };
    QWidget& root_;
    std::function<Kind()> defaultKind_;
    std::function<bool()> canBeginImport_;
    std::function<void(Kind, const QString&)> openImport_;
    std::function<void(const QString&)> report_;
    std::vector<Canvas> canvases_;
    bool opening_ = false;
};

} // namespace vg::ui
