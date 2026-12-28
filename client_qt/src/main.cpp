#include "raw_input_filter.h"
#include "remote_controller_vm.h"
#include "video_rhi_item.h"

#include <QGuiApplication>
#include <QQmlApplicationEngine>
#include <QQmlContext>
#include <QQuickStyle>
#include <QQuickWindow>
#include <QSGRendererInterface>

int main(int argc, char* argv[]) {
#if defined(_WIN32)
    // Pin Qt 6 SceneGraph RHI to Direct3D 11 for zero-copy D3D11VA texture sharing
    QQuickWindow::setGraphicsApi(QSGRendererInterface::Direct3D11);
#endif
    QQuickStyle::setStyle(QStringLiteral("Basic"));

    QGuiApplication app(argc, argv);
    app.setApplicationName(QStringLiteral("RemoteDeck"));
    app.setOrganizationName(QStringLiteral("RemoteDeck"));

    remotedeck::qt::RemoteControllerVM controller_vm;
    remotedeck::qt::RawInputFilter raw_input;
    raw_input.SetRelativeMouseCallback([&controller_vm](int dx, int dy) {
        controller_vm.sendMouseRel(dx, dy);
    });
    app.installNativeEventFilter(&raw_input);

    QWindow* main_window = nullptr;
    QObject::connect(&controller_vm, &remotedeck::qt::RemoteControllerVM::inputModeChanged,
                     &app, [&raw_input, &main_window](bool rel) {
                         void* hwnd = main_window ? reinterpret_cast<void*>(main_window->winId()) : nullptr;
                         raw_input.SetRelativeModeEnabled(rel, hwnd);
                     });
    QObject::connect(&app, &QGuiApplication::applicationStateChanged,
                     &app, [&controller_vm](Qt::ApplicationState state) {
                         if (state != Qt::ApplicationActive && controller_vm.relativeMouse()) {
                             controller_vm.setRelativeMouse(false);
                         }
                     });

    QQmlApplicationEngine engine;
    engine.rootContext()->setContextProperty(QStringLiteral("controllerVM"), &controller_vm);

    QObject::connect(&engine, &QQmlApplicationEngine::objectCreationFailed,
                     &app, []() { QCoreApplication::exit(-1); },
                     Qt::QueuedConnection);

    engine.loadFromModule(QStringLiteral("RemoteDeck.UI"), QStringLiteral("Main"));
    for (QObject* obj : engine.rootObjects()) {
        if (auto* win = qobject_cast<QWindow*>(obj)) {
            main_window = win;
            win->showNormal();
            win->raise();
            win->requestActivate();
        }
    }
    return app.exec();
}
