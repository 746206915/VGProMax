#include <QApplication>
#include <QEvent>
#include <QPointer>
#include <QScopedValueRollback>
#include <QSettings>

#include <atomic>

#include <cstdlib>
#include <exception>
#include <windows.h>

#include "../ui/widgets/FluentControlsStyle.h"
#include "../ui/main/MainWindow.h"
#include "../ui/mpr/MprCanvas.h"
#include "StartupLog.h"

void initializeFontAwesomeResources() {
    Q_INIT_RESOURCE(fontawesome);
}

namespace {
struct VulkanWarning {
    QLatin1StringView prefix;
    const char* marker;
    const char* failureMessage = nullptr;
    std::atomic_flag logged = ATOMIC_FLAG_INIT;
};

VulkanWarning vulkanWarnings[] = {
    {"Failed to load vulkan-1:", "warning.qt.vulkan.loader"},
    {"initInstance: No Vulkan library available", "warning.qt.vulkan.loader-unavailable"},
    {"Failed to find vk", "warning.qt.vulkan.entry-point"},
    {"Failed to create Vulkan instance: -9", "warning.qt.vulkan.incompatible-driver"},
    {"QVulkanWindow: Failed to retrieve Vulkan surface", "warning.qt.vulkan.surface"},
    {"QVulkanWindow: No physical devices found", "error.qt.vulkan.window.no-device",
     "Vulkan 视口找不到可用的物理设备。请检查显卡驱动。"},
    {"QVulkanWindow: No graphics queue family found", "error.qt.vulkan.window.no-graphics-queue",
     "当前 Vulkan 设备没有可用的图形队列。请检查显卡驱动。"},
    {"QVulkanWindow: No present queue family found", "error.qt.vulkan.window.no-present-queue",
     "当前 Vulkan 设备无法向此窗口呈现图像：找不到可用的呈现队列。请检查显卡驱动。"},
    {"QVulkanWindow: Physical device surface queries not available", "error.qt.vulkan.window.surface-query",
     "当前 Vulkan 设备不支持查询窗口呈现能力。请检查显卡驱动。"},
    {"QVulkanWindow: Failed to create device: ", "error.qt.vulkan.window.device-create",
     "无法为视口创建 Vulkan 逻辑设备。请检查显卡驱动。"},
    {"QVulkanWindow: Failed to create swap chain: ", "error.qt.vulkan.window.swapchain-create"},
    {"QVulkanWindow: Failed to create renderpass: ", "error.qt.vulkan.window.render-pass-create"},
    {"QVulkanWindow: Failed to create framebuffer: ", "error.qt.vulkan.window.framebuffer-create"},
    {"QVulkanWindow: Device lost", "error.qt.vulkan.window.device-lost"},
    {"QVulkanWindow: Physical device lost", "error.qt.vulkan.window.physical-device-lost"},
    {"Volume3DCanvas: create volume", "warning.vulkan.volume3d.resource"},
};

std::atomic<QtMessageHandler> previousHandler = nullptr;
thread_local const VulkanWarning* exposeFailure = nullptr;
std::atomic<std::terminate_handler> previousTerminate = nullptr;
std::atomic<LPTOP_LEVEL_EXCEPTION_FILTER> previousExceptionFilter = nullptr;

[[noreturn]] void logTerminate() noexcept {
    vg::startup::fatal("fatal.cpp.terminate");
    if (const auto handler = previousTerminate.load()) handler();
    std::abort();
}

LONG WINAPI logUnhandledException(EXCEPTION_POINTERS* exception) noexcept {
    if (exception && exception->ExceptionRecord) {
        const DWORD code = exception->ExceptionRecord->ExceptionCode;
        if (code != EXCEPTION_STACK_OVERFLOW) vg::startup::fatal("fatal.win32.unhandled", code);
    } else {
        vg::startup::fatal("fatal.win32.unhandled");
    }
    const auto handler = previousExceptionFilter.load();
    return handler ? handler(exception) : EXCEPTION_CONTINUE_SEARCH;
}

void startupMessage(QtMsgType type, const QMessageLogContext& context, const QString& message) {
    static std::atomic_flag graphicsWarning = ATOMIC_FLAG_INIT;
    static std::atomic_flag platformWarning = ATOMIC_FLAG_INIT;
    if (type == QtFatalMsg) {
        vg::startup::fatal(message.contains(QStringLiteral("platform plugin"), Qt::CaseInsensitive)
                               ? "fatal.qt.platform-plugin" : "fatal.qt");
    } else if (type == QtWarningMsg || type == QtCriticalMsg) {
        if ((message.startsWith(QLatin1StringView("Could not find the Qt platform plugin")) ||
             message.startsWith(QLatin1StringView("Could not load the Qt platform plugin"))) &&
            !platformWarning.test_and_set(std::memory_order_relaxed))
            vg::startup::mark("warning.qt.platform-plugin");
        for (auto& warning : vulkanWarnings) {
            if (!message.startsWith(warning.prefix))
                continue;
            if (!warning.logged.test_and_set(std::memory_order_relaxed))
                vg::startup::mark(warning.marker);
            if (warning.failureMessage && !exposeFailure)
                exposeFailure = &warning;
            break;
        }
        if (message.contains(QStringLiteral("Vulkan"), Qt::CaseInsensitive) &&
            !graphicsWarning.test_and_set(std::memory_order_relaxed))
            vg::startup::mark("warning.qt.vulkan");
    }
    if (const auto handler = previousHandler.load())
        handler(type, context, message);
}

class StartupApplication final : public QApplication {
public:
    using QApplication::QApplication;

    bool notify(QObject* receiver, QEvent* event) override {
        if (event->type() != QEvent::Expose)
            return QApplication::notify(receiver, event);

        const QPointer canvas(dynamic_cast<MprCanvas*>(receiver));
        const bool initializing = canvas && canvas->isExposed() && !canvas->isValid();
        const QScopedValueRollback<const VulkanWarning*> resetFailure(exposeFailure, nullptr);
        const bool handled = QApplication::notify(receiver, event);
        if (initializing && exposeFailure && canvas && !canvas->isValid()) {
            const auto reason = QString::fromUtf8(exposeFailure->failureMessage);
            auto* target = canvas.data();
            QMetaObject::invokeMethod(target, [target, reason] {
                if (!target->isValid())
                    target->dispatchVulkanFailure(reason);
            }, Qt::QueuedConnection);
        }
        return handled;
    }
};

int runApplication() {
    initializeFontAwesomeResources();
    vg::startup::mark("stage QApplication.begin");
    int argc = __argc;
    StartupApplication app(argc, __argv);
    QCoreApplication::setOrganizationName(QStringLiteral("VGProMax"));
    QCoreApplication::setApplicationName(QStringLiteral("VGProMax"));
    vg::startup::mark("stage QApplication.ready");
    QSettings appearanceSettings;
    app.setProperty(vg::ui::fluent_detail::appearanceProperty,
                    appearanceSettings.value(QStringLiteral("appearanceMode"), 0).toInt());
    vg::ui::applyFluentControlsStyle(app);
    vg::startup::mark("stage shell.construct.begin");
    MainWindow window;
    if (!window.isVulkanReady())
        return 2;
    vg::startup::mark("stage shell.construct.ready");
    vg::startup::mark("stage shell.show.begin");
    window.show();
    vg::startup::mark("stage shell.show.returned");
    if (!window.isVulkanReady())
        return 2;
    vg::startup::mark("stage event-loop.begin");
    const int result = app.exec();
    vg::startup::mark("stage event-loop.returned");
    return window.isVulkanReady() ? result : 2;
}
}

int WINAPI WinMain(HINSTANCE, HINSTANCE, LPSTR, int) {
    const auto logLocation = vg::startup::openLog();
    vg::startup::mark("stage WinMain.enter");
    previousTerminate.store(std::set_terminate(logTerminate));
    previousExceptionFilter.store(SetUnhandledExceptionFilter(logUnhandledException));
    const auto handler = qInstallMessageHandler(startupMessage);
    previousHandler.store(handler);
    if (logLocation == vg::startup::Location::Unavailable)
        MessageBoxW(nullptr, vg::startup::locationNotice(), L"VGProMax 诊断日志", MB_OK | MB_ICONWARNING);
    int result = 3;
    try {
        result = runApplication();
        vg::startup::mark("stage shutdown.completed", result);
    } catch (...) {
        vg::startup::fatal("fatal.cpp.unhandled");
        const wchar_t* notice = vg::startup::locationNotice();
        MessageBoxW(nullptr, *notice ? notice : L"程序因未处理异常退出。若未关闭诊断日志，请查看软件目录下的 log。",
                    L"VGProMax 未处理异常", MB_OK | MB_ICONERROR);
    }
    qInstallMessageHandler(handler);
    SetUnhandledExceptionFilter(previousExceptionFilter.load());
    std::set_terminate(previousTerminate.load());
    vg::startup::closeLog();
    return result;
}
