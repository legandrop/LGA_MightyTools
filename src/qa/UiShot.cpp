#include "qa/UiShot.h"

#include "platform/AppToggleSystem.h"
#include "qa/NetRetryProbe.h"
#ifdef Q_OS_WIN
#include "qa/WindowPlacementProbe.h"
#endif

#include "app/GeneralPage.h"
#include "app/MainWindow.h"
#include "app/ModuleContextImpl.h"
#include "app/ModuleHost.h"
#include "app/ModuleRegistry.h"
#include "app/SettingsStore.h"
#include "app/TrayMenu.h"
#include "app/WindowParts.h"
#include "core/I18n.h"
#include "core/UiScale.h"
#if defined(Q_OS_WIN) || defined(Q_OS_MACOS)
#include "modules/dictation/DictationOverlay.h"
#endif
#include "modules/diskspace/DiskCard.h"
#include "modules/diskspace/DiskReminderToast.h"
#include "modules/diskspace/DiskSpaceModule.h"
#include "modules/diskspace/DiskState.h"
#include "modules/diskspace/cleanup/CleanupWindow.h"
#include "modules/diskspace/cleanup/SizeListView.h"
#include "modules/meetframe/MeetFrameOverlay.h"
#include "modules/nukeshortcuts/NukeShortcutsState.h"
#include "modules/windowlayouts/WindowLayoutsModule.h"
#include "modules/windowlayouts/WindowLayoutsPanel.h"
#include "dev/PaletteEditor.h"
#include "ui/CustomTooltip.h"
#include "ui/Palette.h"
#include "ui/ShortcutRow.h"
#include "ui/TitleBar.h"
#include "ui/UiWidgets.h"
#include "updates/UpdateDialog.h"
#include "updates/UpdateNotes.h"

#include <QAbstractButton>
#include <QAction>
#include <QApplication>
#include <QCoreApplication>
#include <QComboBox>
#include <QCursor>
#include <QDir>
#include <QElapsedTimer>
#include <QEventLoop>
#include <QEnterEvent>
#include <QFileInfo>
#include <QFontInfo>
#include <QFrame>
#include <QGuiApplication>
#include <QHBoxLayout>
#include <QImage>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QKeyEvent>
#include <QLineEdit>
#include <QMouseEvent>
#include <QPushButton>
#include <QSpinBox>
#include <QLabel>
#include <QMenu>
#include <QMessageBox>
#include <QPixmap>
#include <QProgressDialog>
#include <QSaveFile>
#include <QScopedPointer>
#include <QScrollArea>
#include <QScrollBar>
#include <QTextEdit>
#include <QThread>
#include <QTimer>
#include <QVBoxLayout>
#include <QWheelEvent>
#include <QWindow>
#include <qpa/qwindowsysteminterface.h>

#include <climits>
#include <cstdio>
#include <functional>

// Modelo: src/qa/UiShot.cpp de LGA_FolderSwitch (que viene de LGA_VideoDownloader). Nunca se llama
// show() sobre una ventana de nivel superior (WA_DontShowOnScreen + render), asi que no aparece nada
// ni se toma el foco.
//
// Lo que NO se construye aca, a proposito: QSystemTrayIcon, AppController, UpdateService, el
// servicio de atajos del sistema ni ningun modulo prendido de verdad. El host corre en modo captura:
// los modulos se construyen SIN start() y solo muestran el estado de prueba que les fija el arnes.
// Todo el estado sale de settings en memoria: nunca se lee ni se escribe settings.ini.

namespace {

// Estados del host. Los de cada herramienta son "<id>:<estado>" con los de su captureStates().
const QStringList kHostStates = {
    QStringLiteral("window"),            // forma A con la primera herramienta elegida (datos del canvas)
    QStringLiteral("tooltip"),           // el tooltip propio, de una linea
    QStringLiteral("tooltip-long"),      // el tooltip propio, con dos acciones y un atajo
    QStringLiteral("general"),           // General con herramientas prendidas
    QStringLiteral("general-checking"),  // "Check now" en curso (D-13)
    QStringLiteral("general-retrying"),  // el chequeo fallo y se reintenta (2 de 4)
    QStringLiteral("general-latest"),    // "vX is the latest version"
    QStringLiteral("general-available"), // "vX is available" con "Update"
    QStringLiteral("first-run"),         // primer arranque: todo apagado, bienvenida
    QStringLiteral("help-open"),         // Nuke Shortcuts con «How it works» abierta (D-73)
    QStringLiteral("help-closed"),       // Nuke Shortcuts con «How it works» cerrada
    QStringLiteral("hover-help"),
    QStringLiteral("hover-close"),
    QStringLiteral("tray-menu"),         // menu de la bandeja con secciones e iconos activo/atenuado
    QStringLiteral("tray-menu-empty"),   // menu con todo apagado
    QStringLiteral("update-dialog"),
    QStringLiteral("update-dialog-notes"), // con las novedades (fixture bilingue: --lang es las muestra en castellano)
    QStringLiteral("update-download-retrying"), // la descarga del update se corto y se reintenta (2 de 4)
};

// Estado de cada herramienta en la ventana del canvas (seccion 1 A): Nuke Shortcuts prendida, un
// disco bajo, Link Redirector apagado. Las demas, con su primer estado de captura.
QString canvasState(const QString &id)
{
    if (id == QLatin1String("nukeShortcuts")) {
        return QStringLiteral("on");
    }
    if (id == QLatin1String("diskSpace")) {
        return QStringLiteral("low");
    }
    // Los estados normales del canvas (pOnx('ok'), pFs('on')); si la herramienta todavia no los
    // declara, va con el primero que tenga.
    if (id == QLatin1String("openInNukeX")) {
        return QStringLiteral("ok");
    }
    if (id == QLatin1String("folderSwitch")) {
        return QStringLiteral("on");
    }
    return QString();
}

bool canvasOff(const QString &id)
{
    return id == QLatin1String("linkRedirector") || id == QLatin1String("windowLayouts")
        || id == QLatin1String("appToggle") || id == QLatin1String("mouseButtons") || id == QLatin1String("desktopIcons")
        || id == QLatin1String("dictation");
}

// Prende para captura una herramienta con su estado (vacio = el primero que declara).
bool enable(ModuleHost &host, const QString &id, const QString &state)
{
    if (!host.enableForCapture(id, QString())) {
        return false;
    }
    Module *module = host.module(id);
    if (!state.isEmpty()) {
        return module->applyCaptureState(state);
    }
    const QStringList states = module->captureStates();
    return states.isEmpty() || module->applyCaptureState(states.first());
}

bool canvasFixture(ModuleHost &host, const QString &exceptId)
{
    for (const ModuleDescriptor &d : host.descriptors()) {
        if (d.id == exceptId || canvasOff(d.id)) {
            continue;
        }
        if (!host.enableForCapture(d.id, QString())) {
            fprintf(stderr, "ui-shot: %s could not be built for capture\n", qPrintable(d.id));
            return false;
        }
        const QString wanted = canvasState(d.id);
        const bool known = host.module(d.id)->captureStates().contains(wanted);
        if (!enable(host, d.id, known ? wanted : QString())) {
            fprintf(stderr, "ui-shot: %s rejected its canvas state\n", qPrintable(d.id));
            return false;
        }
    }
    return true;
}

QJsonObject geometryOf(const QWidget *widget, const QWidget *root)
{
    const QPoint topLeft = widget->mapTo(root, QPoint(0, 0));
    return QJsonObject{{QStringLiteral("x"), topLeft.x()},
                       {QStringLiteral("y"), topLeft.y()},
                       {QStringLiteral("w"), widget->width()},
                       {QStringLiteral("h"), widget->height()}};
}

QJsonObject fontOf(const QWidget *widget)
{
    const QFontInfo info(widget->font());
    return QJsonObject{{QStringLiteral("family"), info.family()},
                       {QStringLiteral("weight"), info.weight()},
                       {QStringLiteral("pixelSize"), info.pixelSize()}};
}

void settle(QWidget &root)
{
    // Los layouts de un widget nunca mostrado se resuelven en el primer render: se hacen varias
    // pasadas con los eventos pendientes procesados para no capturar un estado intermedio.
    for (int pass = 0; pass < 3; ++pass) {
        QCoreApplication::sendPostedEvents();
        QPixmap warmup(1, 1);
        root.render(&warmup);
    }
    QCoreApplication::sendPostedEvents();
}

// Un lienzo oscuro para lo que en la app es una ventana propia (el menu, la burbuja, un dialogo).
QWidget *makeCanvas()
{
    auto *canvas = new QWidget;
    canvas->setObjectName(QStringLiteral("central"));
    canvas->setAttribute(Qt::WA_DontShowOnScreen, true);
    Theme::sheet(canvas, QStringLiteral("QWidget#central { background-color: %1; }").arg(QLatin1String(Theme::kDesk)));
    return canvas;
}

// La ventanita del dictado (Windows y macOS): "dictation:overlay-<estado>". Va aparte de los estados de herramienta
// porque es una ventana propia, no la pagina.
QString dictationOverlayState(const QString &state)
{
#if defined(Q_OS_WIN) || defined(Q_OS_MACOS)
    const QString prefix = QStringLiteral("dictation:");
    if (state.startsWith(prefix) && state.mid(prefix.size()).startsWith(QLatin1String("overlay-"))) {
        return state.mid(prefix.size());
    }
#else
    Q_UNUSED(state);
#endif
    return QString();
}

QStringList allStates(const ModuleHost &host)
{
    QStringList states = kHostStates;
#if defined(Q_OS_WIN) || defined(Q_OS_MACOS)
    for (const QString &overlay : DictationOverlay::captureStates()) {
        states << QStringLiteral("dictation:%1").arg(overlay);
    }
#endif
    for (const ModuleDescriptor &d : host.descriptors()) {
        states << QStringLiteral("off:%1").arg(d.id);
        if (d.offNotice) {
            states << QStringLiteral("off:%1:<notice>").arg(d.id);
        }
        if (Module *module = host.module(d.id)) {
            for (const QString &state : module->captureStates()) {
                states << QStringLiteral("%1:%2").arg(d.id, state);
            }
        }
    }
    return states;
}

// Disco de prueba de la sonda: nunca uno real.
DriveInfo probeDrive()
{
    constexpr double kGiB = 1024.0 * 1024.0 * 1024.0;
    DriveInfo drive;
    drive.root = QStringLiteral("C:/");
    drive.label = QStringLiteral("C:");
    drive.name = QStringLiteral("Windows");
    drive.totalBytes = qint64(931 * kGiB);
    drive.freeBytes = qint64(182 * kGiB);
    return drive;
}

} // namespace

int runUiShot(const QStringList &args)
{
    // Segundo cinturon ademas de run_headless.ps1: este exe viaja en el instalador, y con la
    // plataforma de Windows un error de este camino podria mostrar algo en el escritorio.
    if (QGuiApplication::platformName() != QLatin1String("offscreen")) {
        fprintf(stderr, "ui-shot: requires QT_QPA_PLATFORM=offscreen (platform is '%s')\n",
                qPrintable(QGuiApplication::platformName()));
        return 2;
    }
    const int index = args.indexOf(QStringLiteral("--ui-shot"));
    const QString state = args.value(index + 1);

    MemorySettingsStore store;
    HostOptions options;
    options.captureMode = true;
    ModuleHost host(ModuleRegistry::all(), &store, options);

    if (state == QLatin1String("list")) {
        // Para listar los estados de cada herramienta hay que construirlas (en captura, sin start).
        for (const ModuleDescriptor &d : host.descriptors()) {
            host.enableForCapture(d.id, QString());
        }
        for (const QString &s : allStates(host)) {
            fprintf(stdout, "%s\n", qPrintable(s));
        }
        return 0;
    }
    if (index < 0 || index + 2 >= args.size()) {
        fprintf(stderr, "usage: --ui-shot <state|list> <out.png> [--dpr <1..3>] [--ui-scale <0..2>] [--screen-area <w>x<h>] [--scroll <y>] [--help-open]\n");
        return 2;
    }
    const QString outPath = QFileInfo(args.at(index + 2)).absoluteFilePath();
    qreal dpr = 1.0;
    const int dprIndex = args.indexOf(QStringLiteral("--dpr"));
    if (dprIndex >= 0) {
        bool ok = false;
        dpr = args.value(dprIndex + 1).toDouble(&ok);
        if (!ok || dpr < 1.0 || dpr > 3.0) {
            fprintf(stderr, "ui-shot: invalid --dpr\n");
            return 2;
        }
    }
    // --ui-scale (lo aplica main antes de la QApplication, core/UiScale.h): la pantalla de la captura
    // ya tiene ese factor; la imagen se dibuja con el mismo, como la ve el usuario.
    const int uiScale = UiScale::sessionLevel();
    dpr *= UiScale::factor(uiScale);
    AppToggleSystem::setCaptureIconScale(dpr);
    if (!outPath.endsWith(QLatin1String(".png"), Qt::CaseInsensitive) || QFileInfo::exists(outPath)
        || !QFileInfo(outPath).dir().exists()) {
        fprintf(stderr, "ui-shot: output must be a new .png in an existing folder (%s)\n", qPrintable(outPath));
        return 2;
    }

    // El tooltip propio (ui/CustomTooltip), suelto: es una ventana aparte y se captura a si mismo.
    if (state == QLatin1String("tooltip") || state == QLatin1String("tooltip-long")) {
        const QString text = state == QLatin1String("tooltip")
                                 ? I18n::tr("See what is using this drive")
                                 : QStringLiteral("<span style='color:#E8E8E8'><b>Click:</b></span> %1<sbr/>"
                                                  "<span style='color:#E8E8E8'><b>Shift+Click:</b></span> %2"
                                                  "<div align='center'><span style='color:#E8E8E8'><b>Ctrl+Alt+O</b></span></div>")
                                       .arg(I18n::tr("While a drive stays low.<br>Drives are checked every %1 min.").arg(15),
                                            I18n::tr("Remove this rule (deletes nothing)"));
        return CustomTooltip::instance()->debugGrabToFile(text, outPath) ? 0 : 1;
    }

    // "<id>:<estado>" de una herramienta, u "off:<id>[:<aviso>]".
    QString moduleId;
    QString moduleState;
    QString offId;
    QString offNotice;
    const QString overlayState = dictationOverlayState(state);
    if (!overlayState.isEmpty()) {
        // se arma mas abajo, sobre el lienzo oscuro
    } else if (state.startsWith(QLatin1String("off:"))) {
        const QStringList parts = state.split(QLatin1Char(':'));
        offId = parts.value(1);
        offNotice = parts.value(2);
        if (!host.descriptor(offId)) {
            fprintf(stderr, "ui-shot: unknown tool '%s'\n", qPrintable(offId));
            return 2;
        }
    } else if (state.contains(QLatin1Char(':'))) {
        moduleId = state.section(QLatin1Char(':'), 0, 0);
        moduleState = state.section(QLatin1Char(':'), 1);
        if (!host.descriptor(moduleId)) {
            fprintf(stderr, "ui-shot: unknown tool '%s'\n", qPrintable(moduleId));
            return 2;
        }
    } else if (!kHostStates.contains(state)) {
        fprintf(stderr, "ui-shot: unknown state '%s' (--ui-shot list)\n", qPrintable(state));
        return 2;
    }

    const bool firstRun = state == QLatin1String("first-run") || state == QLatin1String("tray-menu-empty");
    if (!firstRun && !canvasFixture(host, offId.isEmpty() ? moduleId : offId)) {
        return 1;
    }
    if (!moduleId.isEmpty() && !enable(host, moduleId, moduleState)) {
        // Un estado que no existe es un error: nunca se reemplaza por otro.
        fprintf(stderr, "ui-shot: %s does not know the state '%s'\n", qPrintable(moduleId), qPrintable(moduleState));
        return 2;
    }

    MainWindow mainWindow(&host, MainWindow::Mode::Capture, nullptr);
    mainWindow.setAttribute(Qt::WA_DontShowOnScreen, true);
    mainWindow.generalPage()->setAutoStart(!firstRun, true);
    mainWindow.generalPage()->setCheckUpdatesAtStartup(true);
    // El canvas muestra "v1.00 · up to date" (chequeo hecho); el primer arranque, todavia sin chequear.
    if (!firstRun) {
        mainWindow.setUpdateState(UpdateRowState{UpdateRowState::Kind::Latest, QStringLiteral(MIGHTYTOOLS_VERSION)});
    }
    mainWindow.setFirstRun(firstRun);
    if (state == QLatin1String("general-checking")) {
        mainWindow.setUpdateState(UpdateRowState{UpdateRowState::Kind::Checking, QString()});
    } else if (state == QLatin1String("general-retrying")) {
        mainWindow.setUpdateState(UpdateRowState{UpdateRowState::Kind::Retrying, QString(), 2, 4});
    } else if (state == QLatin1String("general-available")) {
        mainWindow.setUpdateState(UpdateRowState{UpdateRowState::Kind::Available, QStringLiteral("1.01")});
    }

    QString page = MainWindow::kGeneral;
    // El «?» solo se enciende en la pagina de una herramienta (en General no hay franja).
    const bool helpState = state == QLatin1String("help-open") || state == QLatin1String("help-closed")
                           || state == QLatin1String("hover-help");
    if ((state == QLatin1String("window") || helpState) && !host.descriptors().isEmpty()) {
        page = host.descriptor(QStringLiteral("nukeShortcuts")) ? QStringLiteral("nukeShortcuts") : host.descriptors().first().id;
    } else if (!offId.isEmpty()) {
        page = offId;
        mainWindow.setOffNoticeCaptureState(offId, offNotice.isEmpty() ? QStringLiteral("none") : offNotice);
    } else if (!moduleId.isEmpty()) {
        page = moduleId;
    }
    mainWindow.selectPage(page);
    // En captura la franja «How it works» arranca cerrada; "help-open" o --help-open (con cualquier estado de
    // herramienta) la abren.
    if (state == QLatin1String("help-open") || args.contains(QStringLiteral("--help-open"))) {
        mainWindow.setHelpOpen(true);
    }
    settle(mainWindow);
    // --scroll <y>: la pagina desplazada (una pagina larga, como la de Dictation, no entra en el alto de la ventana).
    const int scrollIndex = args.indexOf(QStringLiteral("--scroll"));
    if (scrollIndex >= 0) {
        for (QScrollArea *pane : mainWindow.findChildren<QScrollArea *>(QStringLiteral("pane"))) {
            if (pane->isVisibleTo(&mainWindow)) pane->verticalScrollBar()->setValue(args.value(scrollIndex + 1).toInt());
        }
        settle(mainWindow);
    }

    QWidget *root = &mainWindow;
    QScopedPointer<QWidget> canvas;

    if (!moduleId.isEmpty()) {
        // Lo que no es el panel (dialogo, burbuja, menu) lo arma el modulo sin exec() ni show().
        canvas.reset(makeCanvas());
        QWidget *widget = host.module(moduleId)->createCaptureWidget(moduleState, canvas.data());
        if (widget) {
            auto *layout = new QVBoxLayout(canvas.data());
            layout->setContentsMargins(20, 20, 20, 20);
            widget->setWindowFlags(Qt::Widget);
            layout->addWidget(widget);
            root = canvas.data();
            settle(*root);
            root->adjustSize();
            settle(*root);
        } else {
            canvas.reset();
        }
    } else if (state == QLatin1String("hover-help") || state == QLatin1String("hover-close")) {
        const QString name = state == QLatin1String("hover-help") ? QStringLiteral("Help") : QStringLiteral("Close");
        for (QAbstractButton *button : mainWindow.titleBar()->findChildren<QAbstractButton *>()) {
            if (button->accessibleName() == name) {
                button->setAttribute(Qt::WA_UnderMouse, true);
                button->update();
            }
        }
        settle(mainWindow);
    } else if (state.startsWith(QLatin1String("tray-menu"))) {
        canvas.reset(makeCanvas());
        auto *layout = new QVBoxLayout(canvas.data());
        layout->setContentsMargins(20, 16, 20, 20);
        layout->setSpacing(14);
        // Iconos de la bandeja activo y atenuado, como los pinta AppController (sin QSystemTrayIcon).
        auto *icons = new QHBoxLayout();
        icons->setSpacing(18);
        for (const bool dimmed : {false, true}) {
            auto *icon = new QLabel(canvas.data());
            icon->setObjectName(dimmed ? QStringLiteral("trayIconDimmed") : QStringLiteral("trayIconOn"));
            QPixmap px = trayIcon(dimmed).pixmap(QSize(16, 16), dpr);
            px.setDevicePixelRatio(dpr);
            icon->setPixmap(px);
            icons->addWidget(icon);
        }
        auto *tooltip = new QLabel(trayTooltip(&host), canvas.data());
        tooltip->setObjectName(QStringLiteral("meta"));
        icons->addWidget(tooltip);
        icons->addStretch(1);
        layout->addLayout(icons);
        auto *menu = new QMenu(canvas.data());
        menu->setWindowFlags(Qt::Widget);
        const TrayMenuActions actions = fillTrayMenu(menu, &host);
        menu->setActiveAction(actions.settings);
        layout->addWidget(menu);
        root = canvas.data();
        settle(*root);
        root->adjustSize();
        settle(*root);
    } else if (!overlayState.isEmpty()) {
#if defined(Q_OS_WIN) || defined(Q_OS_MACOS)
        canvas.reset(makeCanvas());
        auto *layout = new QVBoxLayout(canvas.data());
        layout->setContentsMargins(20, 20, 20, 20);
        DictationOverlay *overlay = DictationOverlay::createCaptureWidget(overlayState, canvas.data());
        if (!overlay) {
            fprintf(stderr, "ui-shot: the dictation overlay does not know the state '%s'\n", qPrintable(overlayState));
            return 2;
        }
        layout->addWidget(overlay);
        root = canvas.data();
        settle(*root);
        root->adjustSize();
        settle(*root);
#endif
    } else if (state == QLatin1String("update-dialog")) {
        canvas.reset(createUpdateAvailableDialog(nullptr, QStringLiteral("LGA Mighty Tools"), QStringLiteral("1.01"),
                                                 QStringLiteral(MIGHTYTOOLS_VERSION)));
        canvas->setAttribute(Qt::WA_DontShowOnScreen, true);
        root = canvas.data();
        settle(*root);
        root->adjustSize();
        settle(*root);
    } else if (state == QLatin1String("update-dialog-notes")) {
        // Un whats_new.json de prueba como el que publica build_whats_new.py en un producto bilingue: la
        // 1.52 ya instalada no entra en el rango.
        const QByteArray fixture = R"({"schemaVersion":1,"product":"legandrop/LGA_MightyTools","name":"LGA Mighty Tools",
          "versions":[
           {"version":"1.53","items":[
             {"kind":"new","text":"Meet Frame: con Alt+Shift+Win+M aparece un marco para compartir solo esa parte de la pantalla.",
              "text_en":"Meet Frame: Alt+Shift+Win+M shows a frame to share only that part of the screen."},
             {"kind":"improved","text":"Escape cierra la ventana y la deja en la bandeja.",
              "text_en":"Escape closes the window and leaves Mighty Tools in the tray."},
             {"kind":"fixed","text":"El cartel de update muestra las novedades.",
              "text_en":"The update window shows what's new."}]},
           {"version":"1.52","items":[{"kind":"fixed","text":"Ya instalada: no aparece.","text_en":"Already installed: not shown."}]}]})";
        canvas.reset(createUpdateAvailableDialog(nullptr, QStringLiteral("LGA Mighty Tools"), QStringLiteral("1.53"),
                                                 QStringLiteral("1.52"),
                                                 UpdateNotes::html(fixture, QStringLiteral("1.52"), QStringLiteral("1.53"))));
        canvas->setAttribute(Qt::WA_DontShowOnScreen, true);
        root = canvas.data();
        settle(*root);
        root->adjustSize();
        settle(*root);
    } else if (state == QLatin1String("update-download-retrying")) {
        // El dialogo de la descarga como lo deja UpdateService al cortarse a la mitad: barra en 42 % y el
        // texto del segundo intento. Sin show(): no se muestra ni arranca la descarga.
        QProgressDialog *progress = createUpdateProgressDialog(nullptr, QStringLiteral("LGA Mighty Tools"), QStringLiteral("1.01"));
        progress->setAttribute(Qt::WA_DontShowOnScreen, true);
        progress->setMinimumDuration(INT_MAX); // que su timer interno no lo muestre solo
        progress->setMaximum(100);
        progress->setValue(42);
        progress->setLabelText(updateProgressText(QStringLiteral("LGA Mighty Tools"), QStringLiteral("1.01"), 2, 4));
        canvas.reset(progress);
        root = canvas.data();
        settle(*root);
        root->adjustSize();
        settle(*root);
    }
    QWidget &window = *root;

    const QSize logical = window.size();
    QPixmap pixmap(logical * dpr);
    pixmap.setDevicePixelRatio(dpr);
    // Magenta: si algo queda sin pintar, salta a la vista en vez de confundirse con el fondo.
    pixmap.fill(Qt::magenta);
    window.render(&pixmap, QPoint(), QRegion(), QWidget::DrawWindowBackground | QWidget::DrawChildren);

    const QImage image = pixmap.toImage().convertToFormat(QImage::Format_RGB32);
    if (!image.save(outPath, "PNG")) {
        fprintf(stderr, "ui-shot: could not save %s\n", qPrintable(outPath));
        return 1;
    }
    const QImage check(outPath);
    if (check.size() != logical * dpr) {
        fprintf(stderr, "ui-shot: saved image has unexpected size\n");
        return 1;
    }

    // Guarda de fuente: sin Inter la captura no sirve de evidencia (todo sale "un poco distinto").
    const QFontInfo windowFont(window.font());
    const bool fontOk = windowFont.family() == QLatin1String("Inter");

    QJsonObject descriptor;
    descriptor.insert(QStringLiteral("state"), state);
    descriptor.insert(QStringLiteral("dpr"), dpr);
    descriptor.insert(QStringLiteral("uiScale"), uiScale);
    descriptor.insert(QStringLiteral("screenDpr"), qApp->devicePixelRatio());
    descriptor.insert(QStringLiteral("logical"), QJsonArray{logical.width(), logical.height()});
    descriptor.insert(QStringLiteral("physical"), QJsonArray{check.width(), check.height()});
    descriptor.insert(QStringLiteral("pid"), qint64(QCoreApplication::applicationPid()));
    descriptor.insert(QStringLiteral("version"), QStringLiteral(MIGHTYTOOLS_VERSION));
    descriptor.insert(QStringLiteral("platform"), QGuiApplication::platformName());
    descriptor.insert(QStringLiteral("fixture"), true);
    descriptor.insert(QStringLiteral("page"), mainWindow.currentPage());
    descriptor.insert(QStringLiteral("toolsOn"), QJsonArray::fromStringList(host.runningIds()));
    descriptor.insert(QStringLiteral("windowFont"), fontOf(&window));
    QJsonArray tree;
    for (QWidget *widget : window.findChildren<QWidget *>()) {
        if (!widget->isVisibleTo(&window)) {
            continue;
        }
        QJsonObject entry = geometryOf(widget, &window);
        entry.insert(QStringLiteral("class"), QString::fromLatin1(widget->metaObject()->className()));
        entry.insert(QStringLiteral("name"), widget->objectName());
        if (auto *label = qobject_cast<QLabel *>(widget)) {
            entry.insert(QStringLiteral("text"), label->text().left(80));
            entry.insert(QStringLiteral("font"), fontOf(widget));
            // Para detectar textos cortados (un idioma mas largo): el ancho del texto en una linea contra el
            // ancho del label. Solo sin ajuste de linea y sin texto enriquecido.
            if (!label->wordWrap() && label->textFormat() != Qt::RichText && !label->text().contains(QLatin1Char('<'))) {
                const int textWidth = label->fontMetrics().horizontalAdvance(label->text());
                const QMargins margins = label->contentsMargins();
                const int room = label->width() - margins.left() - margins.right();
                entry.insert(QStringLiteral("textWidth"), textWidth);
                entry.insert(QStringLiteral("clipped"), textWidth > room);
            }
        } else if (auto *button = qobject_cast<QAbstractButton *>(widget)) {
            entry.insert(QStringLiteral("text"), button->text().left(80));
            entry.insert(QStringLiteral("checked"), button->isChecked());
            entry.insert(QStringLiteral("font"), fontOf(widget));
        }
        tree.append(entry);
    }
    descriptor.insert(QStringLiteral("widgets"), tree);

    QSaveFile json(outPath + QStringLiteral(".json"));
    if (!json.open(QIODevice::WriteOnly) || json.write(QJsonDocument(descriptor).toJson()) < 0 || !json.commit()) {
        fprintf(stderr, "ui-shot: could not write the .json descriptor\n");
        return 1;
    }
    if (!fontOk) {
        fprintf(stderr, "ui-shot: font resolved to '%s', expected Inter\n", qPrintable(windowFont.family()));
        return 1;
    }
    fprintf(stdout, "ui-shot ok state=%s size=%dx%d dpr=%.2f uiScale=%d font=%s\n", qPrintable(state),
            logical.width(), logical.height(), dpr, uiScale, qPrintable(windowFont.family()));
    return 0;
}

// Match words de Link Redirector con clicks y teclas que entran por el sistema de ventanas (no un
// sendEvent): Qt aplica la politica de foco real, la de un click de Lega. Ventana offscreen.
int runMatchWordsProbe()
{
    int failures = 0;
    const auto check = [&failures](bool ok, const QString &what) {
        fprintf(stdout, "%s %s\n", ok ? "ok  " : "FAIL", qPrintable(what));
        if (!ok) {
            ++failures;
        }
    };
    MemorySettingsStore store;
    HostOptions options;
    options.captureMode = true;
    ModuleHost host(ModuleRegistry::all(), &store, options);
    if (!enable(host, QStringLiteral("linkRedirector"), QString())) {
        fprintf(stderr, "ui-probe: linkRedirector could not be built\n");
        return 1;
    }
    MainWindow mainWindow(&host, MainWindow::Mode::Capture, nullptr);
    mainWindow.selectPage(QStringLiteral("linkRedirector"));
    mainWindow.show();
    mainWindow.activateWindow();
    settle(mainWindow);
    auto *edit = mainWindow.findChild<QTextEdit *>(QStringLiteral("linkRedirectorMatchWords"));
    check(edit != nullptr, QStringLiteral("el panel tiene el campo Match words"));
    if (!edit) {
        return 1;
    }
    QWindow *window = mainWindow.windowHandle();
    check(window != nullptr, QStringLiteral("la ventana tiene su QWindow"));
    if (!window) {
        return 1;
    }
    fprintf(stdout, "info focusPolicy=%d viewportPolicy=%d readOnly=%d enabled=%d visible=%d inputMethod=%d\n", int(edit->focusPolicy()),
            int(edit->viewport()->focusPolicy()), edit->isReadOnly(), edit->isEnabled(), edit->isVisible(), edit->testAttribute(Qt::WA_InputMethodEnabled));
    const QPoint local = edit->viewport()->mapTo(&mainWindow, QPoint(20, 10));
    QWidget *under = mainWindow.childAt(local);
    fprintf(stdout, "info childAt=%s (%s)\n", under ? under->metaObject()->className() : "null",
            under ? qPrintable(under->objectName()) : "");
    const QPointF pos(local);
    QWindowSystemInterface::handleMouseEvent(window, pos, window->mapToGlobal(pos), Qt::LeftButton, Qt::LeftButton,
                                             QEvent::MouseButtonPress);
    QWindowSystemInterface::handleMouseEvent(window, pos, window->mapToGlobal(pos), Qt::NoButton, Qt::LeftButton,
                                             QEvent::MouseButtonRelease);
    QWindowSystemInterface::flushWindowSystemEvents();
    settle(mainWindow);
    QWidget *focused = QApplication::focusWidget();
    check(focused == edit || (focused && edit->isAncestorOf(focused)),
          QStringLiteral("un click en el campo le da el teclado (foco en %1)")
              .arg(focused ? QString::fromLatin1(focused->metaObject()->className()) + QLatin1Char(' ') + focused->objectName()
                           : QStringLiteral("nadie")));
    for (const QChar c : QStringLiteral("abc")) {
        const int key = Qt::Key_A + (c.unicode() - 'a');
        QWindowSystemInterface::handleKeyEvent(window, QEvent::KeyPress, key, Qt::NoModifier, QString(c));
        QWindowSystemInterface::handleKeyEvent(window, QEvent::KeyRelease, key, Qt::NoModifier, QString(c));
    }
    QWindowSystemInterface::flushWindowSystemEvents();
    settle(mainWindow);
    check(edit->toPlainText().contains(QStringLiteral("abc")),
          QStringLiteral("lo tipeado entra en el campo (texto: '%1')").arg(edit->toPlainText()));
    fprintf(stdout, "%s: %d fallas\n", failures == 0 ? "ui-probe ok" : "ui-probe FALLO", failures);
    return failures == 0 ? 0 : 1;
}

// El icono de la bandeja con otro tamano de interfaz (correr con --ui-scale 0, 1 y 2): repite lo que hace
// el plugin de Windows de Qt 6.5 (QWindowsSystemTrayIcon::createIcon) y exige un pixmap del tamano nativo
// exacto. trayIcon() solo, por el mismo camino, es el control que muestra que la guarda puede fallar.
int runTrayIconProbe()
{
    int failures = 0;
    const auto check = [&failures](bool ok, const QString &what) {
        fprintf(stdout, "%s %s\n", ok ? "ok  " : "FAIL", qPrintable(what));
        if (!ok) {
            ++failures;
        }
    };
    const qreal dpr = qApp->devicePixelRatio();
    const auto viaQt = [](const QIcon &icon, int native) {
        const QSize size = icon.actualSize(QSize(native, native));
        return icon.pixmap(size).size();
    };
    for (const int native : {16, 20, 24, 32}) {
        for (const bool dimmed : {false, true}) {
            const QSize got = viaQt(systemTrayIcon(dimmed), native);
            check(got == QSize(native, native), QStringLiteral("bandeja %1 px%2 con DPR %3: pixmap de %4x%5")
                                                    .arg(native).arg(dimmed ? QStringLiteral(" atenuado") : QString())
                                                    .arg(dpr).arg(got.width()).arg(got.height()));
        }
    }
    const QSize plain = viaQt(trayIcon(false), 16);
    fprintf(stdout, "info trayIcon() sin el motor, 16 px con DPR %.2f: %dx%d (%s)\n", dpr, plain.width(), plain.height(),
            plain == QSize(16, 16) ? "igual" : "distinto: el problema que corrige systemTrayIcon");
    fprintf(stdout, "%s: %d fallas\n", failures == 0 ? "tray-icon ok" : "tray-icon FALLO", failures);
    return failures == 0 ? 0 : 1;
}

int runRebuildProbe()
{
    int failures = 0;
    const auto check = [&failures](bool ok, const QString &what) {
        fprintf(stdout, "%s %s\n", ok ? "ok  " : "FAIL", qPrintable(what));
        if (!ok) {
            ++failures;
        }
    };
    MemorySettingsStore store;
    HostOptions options;
    options.captureMode = true;
    ModuleHost host(ModuleRegistry::all(), &store, options);
    QStringList ids;
    for (const ModuleDescriptor &d : host.descriptors()) {
        ids << d.id;
        if (d.id != QLatin1String("linkRedirector") && !enable(host, d.id, QString())) {
            fprintf(stderr, "no se pudo construir %s\n", qPrintable(d.id));
            return 1;
        }
    }
    MainWindow w(&host, MainWindow::Mode::Capture, nullptr);
    w.setAttribute(Qt::WA_DontShowOnScreen, true);
    int rebuilt = 0;
    QObject::connect(&w, &MainWindow::rebuilt, [&rebuilt]() { ++rebuilt; });
    w.show();
    settle(w);
    const auto labelTexts = [&w]() {
        QStringList out;
        for (QLabel *l : w.findChildren<QLabel *>()) {
            out << l->text();
        }
        return out;
    };
    for (int round = 0; round < 6; ++round) {
        const bool es = round % 2 == 0;
        I18n::setLanguage(es ? I18n::Language::Spanish : I18n::Language::English);
        host.refreshDescriptorTexts(ModuleRegistry::all());
        // Como AppController: fuera de la senal, por un timer.
        QTimer::singleShot(0, &w, [&w]() { w.rebuildUi(); });
        for (int i = 0; i < 5; ++i) {
            QCoreApplication::sendPostedEvents();
            QCoreApplication::processEvents();
        }
        settle(w);
        check(rebuilt == round + 1, QStringLiteral("ronda %1: rebuilt emitido (%2)").arg(round).arg(rebuilt));
        check(w.generalPage() != nullptr, QStringLiteral("ronda %1: hay pagina General nueva").arg(round));
        const QStringList texts = labelTexts();
        check(texts.contains(es ? QStringLiteral("Idioma") : QStringLiteral("Language")),
              QStringLiteral("ronda %1: rotulo del idioma en %2").arg(round).arg(es ? "es" : "en"));
        check(!texts.contains(es ? QStringLiteral("Language") : QStringLiteral("Idioma")),
              QStringLiteral("ronda %1: sin restos del otro idioma").arg(round));
        for (const QString &id : ids) {
            w.selectPage(id);
            settle(w);
            check(w.currentPage() == id, QStringLiteral("ronda %1: pagina %2").arg(round).arg(id));
            QPixmap pm = w.grab();
            check(!pm.isNull(), QStringLiteral("ronda %1: %2 se pinta").arg(round).arg(id));
        }
        w.selectPage(QStringLiteral("general"));
        settle(w);
        w.grab();
    }
    // Con una pagina de herramienta elegida, con estado de update y con el primer arranque.
    I18n::setLanguage(I18n::Language::English);
    host.refreshDescriptorTexts(ModuleRegistry::all());
    w.rebuildUi();
    w.selectPage(QStringLiteral("nukeShortcuts"));
    w.setUpdateState(UpdateRowState{UpdateRowState::Kind::Available, QStringLiteral("1.01")});
    settle(w);
    I18n::setLanguage(I18n::Language::Spanish);
    host.refreshDescriptorTexts(ModuleRegistry::all());
    w.rebuildUi();
    settle(w);
    check(w.currentPage() == QLatin1String("nukeShortcuts"), QStringLiteral("la pagina elegida sobrevive al rearmado"));
    check(labelTexts().contains(QStringLiteral("Atajos")), QStringLiteral("el panel de la herramienta sale en espanol (%1)").arg(labelTexts().join(QStringLiteral("|")).left(200)));
    w.selectPage(QStringLiteral("general"));
    settle(w);
    check(labelTexts().contains(QStringLiteral("v1.01 disponible")) , QStringLiteral("el estado de update sobrevive (%1)").arg(labelTexts().filter(QStringLiteral("v1.0")).join(QStringLiteral("|"))));
    w.setFirstRun(true);
    w.rebuildUi();
    settle(w);
    check(w.generalPage()->firstRun(), QStringLiteral("el primer arranque sobrevive"));
    check(labelTexts().contains(QStringLiteral("LGA Mighty Tools")), QStringLiteral("la bienvenida sale"));
    // Apagar y prender una herramienta despues de rearmar (el host y la ventana siguen de la mano).
    host.setEnabled(QStringLiteral("diskSpace"), false);
    settle(w);
    w.selectPage(QStringLiteral("diskSpace"));
    settle(w);
    check(labelTexts().contains(QStringLiteral("Disk Space está apagada")), QStringLiteral("apagar despues de rearmar no rompe"));
    // La traduccion de Qt (qtbase_es.qm, instalada con el idioma): botones estandar y menu contextual de los
    // campos salen en espanol, y vuelven a ingles con el idioma.
    const auto qtTexts = []() {
        QMessageBox box;
        box.setStandardButtons(QMessageBox::Ok | QMessageBox::Cancel);
        QLineEdit edit;
        QStringList menuTexts;
        QMenu *menu = edit.createStandardContextMenu();
        for (QAction *action : menu->actions()) {
            menuTexts << action->text();
        }
        delete menu;
        return QStringList{box.button(QMessageBox::Ok)->text(), box.button(QMessageBox::Cancel)->text(),
                           menuTexts.join(QLatin1Char('|'))};
    };
    I18n::setLanguage(I18n::Language::Spanish);
    const QStringList es = qtTexts();
    check(es.at(0) == QStringLiteral("Aceptar") && es.at(1) == QStringLiteral("Cancelar")
              && es.at(2).contains(QStringLiteral("Deshacer")) && es.at(2).contains(QStringLiteral("Pegar")),
          QStringLiteral("Qt en espanol: botones y menu contextual (%1)").arg(es.join(QStringLiteral(" / "))));
    I18n::setLanguage(I18n::Language::English);
    const QStringList en = qtTexts();
    check(en.at(0) == QStringLiteral("OK") && en.at(1) == QStringLiteral("Cancel")
              && en.at(2).contains(QStringLiteral("Undo")),
          QStringLiteral("Qt de vuelta en ingles (%1)").arg(en.join(QStringLiteral(" / "))));
    fprintf(stdout, "%s: %d fallas\n", failures == 0 ? "rebuild-probe ok" : "rebuild-probe FALLO", failures);
    return failures == 0 ? 0 : 1;
}

// --ui-probe threshold-drag: la marca del umbral de un disco se arrastra con el mouse. Tarjeta interactiva real
// en offscreen, con eventos de mouse mandados a la barra (nunca al escritorio). Mientras se arrastra cambian
// el numero y el texto, sin guardar; al soltar se guarda UNA vez. Probado en GB y en %.
int runThresholdDragProbe()
{
    int failures = 0;
    const auto check = [&failures](bool ok, const QString &what) {
        fprintf(stdout, "%s %s\n", ok ? "ok  " : "FAIL", qPrintable(what));
        if (!ok) {
            ++failures;
        }
    };
    const auto settle = []() {
        for (int i = 0; i < 5; ++i) {
            QCoreApplication::sendPostedEvents();
            QCoreApplication::processEvents();
        }
    };

    DiskState state(nullptr);
    state.addDiskWatch(QStringLiteral("C:/"), QStringLiteral("Windows"));
    state.setDriveReadings({probeDrive()}, QStringList(), true, QDateTime::currentDateTime());
    state.setDiskThreshold(QStringLiteral("C:/"), 50, DiskWatch::Unit::GB);
    int saves = 0;
    QObject::connect(&state, &DiskState::changed, [&saves]() { ++saves; });

    QWidget host;
    auto *layout = new QVBoxLayout(&host);
    auto *card = new DiskCard(&state, true, &host);
    layout->addWidget(card);
    QObject::connect(&state, &DiskState::changed, card, &DiskCard::refresh);
    host.resize(440, 260);
    host.show();
    settle();

    auto *bar = card->findChild<UsageBar *>();
    auto *spin = card->findChild<QSpinBox *>(QStringLiteral("threshold"));
    check(bar && spin, QStringLiteral("la fila tiene su barra y su campo"));
    if (!bar || !spin) {
        fprintf(stdout, "threshold-drag FALLO: %d fallas\n", failures);
        return 1;
    }
    check(!bar->testAttribute(Qt::WA_TransparentForMouseEvents) && bar->cursor().shape() == Qt::SizeHorCursor,
          QStringLiteral("la barra toma el mouse y muestra el cursor de arrastre"));

    const auto send = [bar](QEvent::Type type, double fraction, Qt::MouseButtons buttons) {
        const QPointF local(fraction * bar->width(), bar->height() / 2.0);
        QMouseEvent event(type, local, bar->mapToGlobal(local), Qt::LeftButton, buttons, Qt::NoModifier);
        QCoreApplication::sendEvent(bar, &event);
    };
    const auto watchValue = [&state]() { return state.diskWatches().value(0).value; };

    // GB: 931 GB de total. La marca al 90 % del ancho = 10 % libre = 93 GB.
    const int savesBefore = saves;
    send(QEvent::MouseButtonPress, 0.80, Qt::LeftButton);
    send(QEvent::MouseMove, 0.90, Qt::LeftButton);
    settle();
    check(spin->value() == 93, QStringLiteral("GB: arrastrando al 90 % el numero muestra 93 (muestra %1)").arg(spin->value()));
    check(watchValue() == 50 && saves == savesBefore, QStringLiteral("GB: mientras se arrastra no se guarda nada"));
    send(QEvent::MouseButtonRelease, 0.90, Qt::NoButton);
    settle();
    check(watchValue() == 93, QStringLiteral("GB: al soltar se guarda 93 (guardado %1)").arg(watchValue()));
    check(saves == savesBefore + 1, QStringLiteral("GB: se guarda una sola vez (%1)").arg(saves - savesBefore));

    // Extremos: nunca menos de 1 ni mas que el disco.
    send(QEvent::MouseButtonPress, 1.0, Qt::LeftButton);
    send(QEvent::MouseButtonRelease, 1.0, Qt::NoButton);
    settle();
    check(watchValue() == 1, QStringLiteral("GB: al extremo derecho el limite es 1 (%1)").arg(watchValue()));
    send(QEvent::MouseButtonPress, 0.0, Qt::LeftButton);
    send(QEvent::MouseButtonRelease, 0.0, Qt::NoButton);
    settle();
    check(watchValue() == 931, QStringLiteral("GB: al extremo izquierdo el limite es el disco entero (%1)").arg(watchValue()));

    // Porcentaje.
    state.setDiskThreshold(QStringLiteral("C:/"), 10, DiskWatch::Unit::Percent);
    settle();
    bar = card->findChild<UsageBar *>();
    spin = card->findChild<QSpinBox *>(QStringLiteral("threshold"));
    send(QEvent::MouseButtonPress, 0.75, Qt::LeftButton);
    send(QEvent::MouseMove, 0.70, Qt::LeftButton);
    settle();
    check(spin->value() == 30, QStringLiteral("%: arrastrando al 70 % el numero muestra 30 (muestra %1)").arg(spin->value()));
    send(QEvent::MouseButtonRelease, 0.70, Qt::NoButton);
    settle();
    check(watchValue() == 30 && state.diskWatches().value(0).unit == DiskWatch::Unit::Percent,
          QStringLiteral("%: al soltar se guarda 30 % (guardado %1)").arg(watchValue()));

    // Sin moverse: soltar donde ya estaba no guarda.
    const int savesSame = saves;
    send(QEvent::MouseButtonPress, 0.70, Qt::LeftButton);
    send(QEvent::MouseButtonRelease, 0.70, Qt::NoButton);
    settle();
    check(saves == savesSame, QStringLiteral("soltar en el mismo valor no guarda"));

    // La ventana se oculta en medio del arrastre y el soltar nunca llega: el arrastre se corta, no se guarda
    // y el numero vuelve a lo guardado (antes la fila quedaba "editando" para siempre).
    const int savesHide = saves;
    send(QEvent::MouseButtonPress, 0.50, Qt::LeftButton);
    send(QEvent::MouseMove, 0.40, Qt::LeftButton);
    settle();
    host.hide();
    settle();
    check(!bar->isDragging() && spin->value() == 30 && saves == savesHide,
          QStringLiteral("ocultar en medio del arrastre lo corta y vuelve a lo guardado (muestra %1)").arg(spin->value()));
    host.show();
    settle();

    // Un movimiento sin el boton apretado (el soltar se perdio) tambien corta el arrastre.
    send(QEvent::MouseButtonPress, 0.50, Qt::LeftButton);
    send(QEvent::MouseMove, 0.40, Qt::NoButton);
    settle();
    check(!bar->isDragging() && spin->value() == 30, QStringLiteral("moverse sin el boton apretado corta el arrastre (arrastrando %1, muestra %2)").arg(bar->isDragging()).arg(spin->value()));

    // El disco se desenchufa en medio del arrastre: al soltar no se guarda y se vuelve a lo guardado; y un
    // disco desenchufado no se arrastra (ni cursor de arrastre).
    const int savesMissing = saves;
    send(QEvent::MouseButtonPress, 0.50, Qt::LeftButton);
    send(QEvent::MouseMove, 0.40, Qt::LeftButton);
    state.setDriveReadings({}, QStringList(), true, QDateTime::currentDateTime());
    settle();
    bar = card->findChild<UsageBar *>();
    spin = card->findChild<QSpinBox *>(QStringLiteral("threshold"));
    send(QEvent::MouseButtonRelease, 0.40, Qt::NoButton);
    settle();
    check(watchValue() == 30 && spin->value() == 30,
          QStringLiteral("desenchufado en medio del arrastre: no guarda y muestra lo guardado (muestra %1)").arg(spin->value()));
    check(bar->testAttribute(Qt::WA_TransparentForMouseEvents) && bar->cursor().shape() != Qt::SizeHorCursor
              && bar->toolTip().isEmpty(),
          QStringLiteral("desenchufado: la barra no se arrastra, sin cursor ni tooltip de arrastre"));
    Q_UNUSED(savesMissing);

    fprintf(stdout, "%s: %d fallas\n", failures == 0 ? "threshold-drag ok" : "threshold-drag FALLO", failures);
    return failures == 0 ? 0 : 1;
}

// --ui-probe tooltip-hover: el tooltip propio (ui/CustomTooltip) sobre controles reales, en offscreen. El
// cursor que se mueve es el de la plataforma offscreen, nunca el del escritorio. Comprueba que aparece
// recien despues de la demora, donde corresponde, que se oculta al salir y con un click, que el control
// sigue recibiendo sus eventos, y que no queda ningun tooltip nativo.
int runTooltipProbe()
{
    int failures = 0;
    const auto check = [&failures](bool ok, const QString &what) {
        fprintf(stdout, "%s %s\n", ok ? "ok  " : "FAIL", qPrintable(what));
        if (!ok) {
            ++failures;
        }
    };
    const auto wait = [](int msecs) {
        QElapsedTimer timer;
        timer.start();
        while (timer.elapsed() < msecs) {
            QCoreApplication::sendPostedEvents();
            QCoreApplication::processEvents();
            QThread::msleep(5);
        }
    };
    const auto tip = []() -> QLabel * {
        for (QWidget *widget : QApplication::topLevelWidgets()) {
            if (widget->objectName() == QLatin1String("tooltipLabel")) {
                return qobject_cast<QLabel *>(widget);
            }
        }
        return nullptr;
    };
    const auto tipVisible = [&tip]() { return tip() && tip()->isVisible(); };
    const auto enter = [](QWidget *widget) {
        const QPointF local = widget->rect().center();
        QCursor::setPos(widget->mapToGlobal(local.toPoint()));
        QEnterEvent event(local, local, widget->mapToGlobal(local));
        QCoreApplication::sendEvent(widget, &event);
    };
    const auto moveTo = [](QWidget *widget, const QPoint &local) {
        QCursor::setPos(widget->mapToGlobal(local));
        QMouseEvent event(QEvent::MouseMove, QPointF(local), QPointF(widget->mapToGlobal(local)), Qt::NoButton, Qt::NoButton, Qt::NoModifier);
        QCoreApplication::sendEvent(widget, &event);
    };

    // Un widget que cuenta sus Enter: el filtro del tooltip no se los puede comer.
    struct Counter : QWidget
    {
        using QWidget::QWidget;
        int enters = 0;
        void enterEvent(QEnterEvent *) override { ++enters; }
    };

    DiskState state(nullptr);
    state.addDiskWatch(QStringLiteral("C:/"), QStringLiteral("Windows"));
    state.setDriveReadings({probeDrive()}, QStringList(), true, QDateTime::currentDateTime());

    QWidget host;
    auto *layout = new QVBoxLayout(&host);
    auto *card = new DiskCard(&state, true, &host);
    layout->addWidget(card);
    auto *counter = new Counter(&host);
    counter->setFixedSize(60, 20);
    layout->addWidget(counter);
    auto *elided = new ElidedLabel(&host);
    elided->setText(QStringLiteral("C:\\Users\\lega\\AppData\\Local\\Packages\\Some.Long.Package_abcdef\\LocalCache\\Roaming\\App"));
    layout->addWidget(elided);
    auto *list = new SizeListView(&host);
    list->setTree(false);
    list->setColumns(QStringLiteral("Name"), {{QStringLiteral("Size"), 84, SizeListColumn::Kind::Size}});
    QList<SizeListRow> rows;
    for (int i = 0; i < 4; ++i) {
        SizeListRow row;
        row.id = QStringLiteral("r%1").arg(i);
        row.name = QStringLiteral("file%1.bin").arg(i);
        row.tooltip = i == 2 ? row.name : QStringLiteral("C:\\data\\file%1.bin").arg(i);
        if (i == 3) {
            // Como en "What changed": el nombre ES la ruta, y no entra.
            row.name = QStringLiteral("C:\\Users\\lega\\AppData\\Local\\Packages\\Some.Very.Long.Package.Name_abcdefghijk\\LocalCache\\Roaming\\App");
            row.tooltip = row.name;
        }
        row.cells = {QStringLiteral("1.00 GB")};
        rows.append(row);
    }
    list->setRows(rows);
    list->setMinimumHeight(170);
    layout->addWidget(list);
    host.resize(440, 560);
    host.show();
    wait(50);

    // ---- Ningun tooltip nativo en lo que se ve.
    int native = 0;
    for (QWidget *widget : host.findChildren<QWidget *>()) {
        native += widget->toolTip().isEmpty() ? 0 : 1;
    }
    check(native == 0, QStringLiteral("ningun control tiene un tooltip nativo de Qt (%1)").arg(native));

    // ---- Un boton con tooltip: aparece despues de la demora, debajo del boton y centrado.
    auto *explore = card->findChild<QPushButton *>(QStringLiteral("exploreDrive"));
    check(explore != nullptr, QStringLiteral("la fila del disco tiene el boton de lista"));
    if (!explore) {
        fprintf(stdout, "tooltip-hover FALLO: %d fallas\n", failures);
        return 1;
    }
    enter(explore);
    wait(250);
    check(!tipVisible(), QStringLiteral("a los 250 ms todavia no aparece (hay demora)"));
    wait(600);
    check(tipVisible() && tip()->text().contains(I18n::tr("See what is using this drive")),
          QStringLiteral("pasada la demora aparece, con su texto"));
    if (tipVisible()) {
        const QRect shown = tip()->geometry();
        const QPoint anchor = explore->mapToGlobal(QPoint(explore->width() / 2, explore->height()));
        // (Cerca del borde de la ventana el tooltip se corre para no salirse y la flecha lo compensa:
        // lo que tiene que cumplirse es que el boton quede dentro de su ancho.)
        check(shown.top() >= anchor.y() - 12 && shown.top() <= anchor.y() + 4 && shown.left() <= anchor.x() && anchor.x() <= shown.right(),
              QStringLiteral("queda debajo del boton y apuntandole (tooltip %1,%2 %3x%4; ancla %5,%6)")
                  .arg(shown.x()).arg(shown.y()).arg(shown.width()).arg(shown.height()).arg(anchor.x()).arg(anchor.y()));
    }
    // ---- Salir del boton lo oculta en el acto.
    moveTo(&host, QPoint(5, 5));
    wait(20);
    check(!tipVisible(), QStringLiteral("al salir del boton se oculta en el acto"));
    // ---- Con OTRA ventana de la app activa y lejos, el tooltip se sigue acomodando a la ventana de su
    // control (la ventana de limpieza y la principal conviven).
    {
        QWidget other;
        other.resize(200, 100);
        other.move(host.mapToGlobal(QPoint(host.width(), 0)).x() + 700, 0);
        other.show();
        other.activateWindow();
        wait(60);
        const bool otherActive = QApplication::activeWindow() == &other;
        enter(explore);
        wait(850);
        const QPoint anchor = explore->mapToGlobal(QPoint(explore->width() / 2, explore->height()));
        const QRect shown = tipVisible() ? tip()->geometry() : QRect();
        check(tipVisible() && shown.left() <= anchor.x() && anchor.x() <= shown.right(),
              QStringLiteral("con otra ventana activa (%1) el tooltip sigue junto a su boton (tooltip x %2..%3; boton x %4)")
                  .arg(otherActive ? QStringLiteral("activa") : QStringLiteral("no se pudo activar"))
                  .arg(shown.left()).arg(shown.right()).arg(anchor.x()));
        moveTo(&host, QPoint(5, 5));
        other.hide();
        host.activateWindow();
        wait(60);
    }
    // ---- Un click lo oculta, y tambien cancela el que estaba por aparecer.
    enter(explore);
    wait(850);
    const bool shownAgain = tipVisible();
    {
        const QPointF local = explore->rect().center();
        QMouseEvent press(QEvent::MouseButtonPress, local, explore->mapToGlobal(local), Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);
        QCoreApplication::sendEvent(&host, &press);
    }
    wait(20);
    check(shownAgain && !tipVisible(), QStringLiteral("un click lo oculta"));
    enter(explore);
    wait(200);
    {
        QKeyEvent key(QEvent::KeyPress, Qt::Key_Shift, Qt::NoModifier);
        QCoreApplication::sendEvent(&host, &key);
    }
    wait(700);
    check(!tipVisible(), QStringLiteral("una tecla durante la demora lo cancela"));
    moveTo(&host, QPoint(5, 5));

    // ---- El control sigue recibiendo su Enter.
    CustomTooltip::instance()->setToolTip(counter, QStringLiteral("x"));
    enter(counter);
    wait(20);
    // (Mover el cursor de la plataforma tambien genera un Enter: pueden llegar dos.)
    check(counter->enters >= 1, QStringLiteral("el tooltip no se come el Enter del control (%1)").arg(counter->enters));
    moveTo(&host, QPoint(5, 5));
    CustomTooltip::instance()->setToolTip(counter, QString());

    // ---- Texto recortado: tooltip con el texto entero; si entra, ninguno.
    elided->setFixedWidth(120);
    wait(20);
    enter(elided);
    wait(850);
    check(tipVisible() && tip()->text().contains(QStringLiteral("LocalCache")), QStringLiteral("un texto recortado muestra el texto entero"));
    moveTo(&host, QPoint(5, 5));
    wait(20);
    elided->setText(QStringLiteral("corto"));
    wait(20);
    enter(elided);
    wait(850);
    check(!tipVisible(), QStringLiteral("un texto que entra no lleva tooltip"));
    moveTo(&host, QPoint(5, 5));

    // ---- Filas de una lista: la ruta de la fila, anclada a la fila; otra fila, otro tooltip.
    QWidget *viewport = list->viewport();
    const int headerHeight = SizeListView::kHeaderHeight;
    const int rowHeight = SizeListView::kRowHeight;
    moveTo(viewport, QPoint(40, headerHeight + rowHeight / 2));
    wait(850);
    check(tipVisible() && tip()->text().contains(QStringLiteral("file0.bin")) && tip()->text().contains(QStringLiteral("data")),
          QStringLiteral("la fila 0 muestra su ruta"));
    if (tipVisible()) {
        const int rowBottom = viewport->mapToGlobal(QPoint(0, headerHeight + rowHeight)).y();
        check(qAbs(tip()->geometry().top() - rowBottom) <= 12,
              QStringLiteral("el tooltip queda pegado a SU fila (tooltip %1, base de la fila %2)").arg(tip()->geometry().top()).arg(rowBottom));
    }
    moveTo(viewport, QPoint(40, headerHeight + rowHeight + rowHeight / 2));
    wait(20);
    check(!tipVisible(), QStringLiteral("al pasar a otra fila el anterior se oculta"));
    wait(850);
    check(tipVisible() && tip()->text().contains(QStringLiteral("file1.bin")), QStringLiteral("la fila 1 muestra la suya"));
    moveTo(viewport, QPoint(40, headerHeight + 2 * rowHeight + rowHeight / 2));
    wait(850);
    check(!tipVisible(), QStringLiteral("una fila cuya ruta es lo mismo que ya dice no lleva tooltip"));
    moveTo(viewport, QPoint(40, headerHeight + 3 * rowHeight + rowHeight / 2));
    wait(850);
    check(tipVisible() && tip()->text().contains(QStringLiteral("LocalCache")),
          QStringLiteral("una fila cuyo nombre se pinta recortado muestra el nombre entero"));
    // Salir de la lista con un tooltip a la vista.
    const bool visibleBeforeLeaving = tipVisible();
    moveTo(&host, QPoint(5, 5));
    wait(20);
    check(visibleBeforeLeaving && !tipVisible(), QStringLiteral("al salir de la lista con un tooltip a la vista, se oculta"));
    // La ventana del tooltip no toma el mouse: no le saca el hover al control de abajo.
    check(tip() && tip()->windowFlags().testFlag(Qt::WindowTransparentForInput),
          QStringLiteral("la ventana del tooltip es transparente al mouse"));

    fprintf(stdout, "%s: %d fallas\n", failures == 0 ? "tooltip-hover ok" : "tooltip-hover FALLO", failures);
    return failures == 0 ? 0 : 1;
}

// --ui-probe cleanup-freeze <raiz>: la ventana de Disk Space DE VERDAD escanea ese volumen (solo lectura: en
// una corrida automatizada no se guarda el resumen ni se borra nada) y se mide la pausa mas larga del hilo de
// la UI, en cada pestana y al ordenar las listas con el resultado. Con un disco lleno, ninguna pasa de 300 ms.
int runCleanupFreezeProbe(const QStringList &args)
{
    const QString root = args.value(args.indexOf(QStringLiteral("--ui-probe")) + 2);
    if (root.isEmpty() || !QDir(root).exists()) {
        fprintf(stderr, "uso: --ui-probe cleanup-freeze <raiz>\n");
        return 2;
    }
    constexpr qint64 kMaxGapMs = 300;
    int failures = 0;
    DiskState state(nullptr);
    QElapsedTimer total;
    QElapsedTimer beat;
    qint64 worst = 0;
    qint64 worstAt = 0;
    QTimer heart;
    heart.setInterval(5);
    QObject::connect(&heart, &QTimer::timeout, [&]() {
        const qint64 gap = beat.restart();
        if (gap > worst) {
            worst = gap;
            worstAt = total.elapsed();
        }
    });
    // Corre `action` con el latido andando y despues espera a `done`.
    const auto measure = [&](const QString &what, const std::function<void()> &action, const std::function<bool()> &done) {
        worst = 0;
        total.start();
        beat.start();
        heart.start();
        QTimer::singleShot(0, &heart, action);
        do {
            QCoreApplication::processEvents(QEventLoop::WaitForMoreEvents, 20);
        } while (total.elapsed() < 200 || (!done() && total.elapsed() < 240000));
        heart.stop();
        if (beat.elapsed() > worst) { // la pausa en la que se quedo el ultimo latido tambien cuenta
            worst = beat.elapsed();
            worstAt = total.elapsed();
        }
        const bool ok = done() && worst <= kMaxGapMs;
        failures += ok ? 0 : 1;
        fprintf(stdout, "%s %s: %lld ms en total, pausa mas larga %lld ms (a los %lld ms)\n", ok ? "ok  " : "FAIL", qPrintable(what),
                static_cast<long long>(total.elapsed()), static_cast<long long>(worst), static_cast<long long>(worstAt));
        fflush(stdout);
    };
    const auto idle = []() { return true; };
    auto *window = new CleanupWindow(&state, nullptr, false);
    const auto ready = [&]() { return !window->isBusy(); };
    measure(QStringLiteral("abrir y escanear, en What changed"), [&]() { window->openOn(root, CleanupWindow::Changes); }, ready);
    for (const CleanupWindow::Tab tab : {CleanupWindow::Changes, CleanupWindow::Files, CleanupWindow::Folders}) {
        for (const int column : {SizeListView::kNameColumn, 0}) {
            measure(QStringLiteral("ordenar la pestana %1 por la columna %2").arg(tab).arg(column), [&]() { window->sortList(tab, column); }, idle);
        }
    }
    measure(QStringLiteral("cerrar la ventana"), [&]() { delete window; }, idle);
    window = new CleanupWindow(&state, nullptr, false);
    measure(QStringLiteral("abrir y escanear, en Folders"), [&]() { window->openOn(root, CleanupWindow::Folders); }, ready);
    measure(QStringLiteral("volver a abrir en Clean up"), [&]() { window->openOn(root, CleanupWindow::CleanUp); }, idle);
    delete window;
    // Cerrarla en cualquier momento (con una raiz chica, los hilos del arranque y del cierre siguen corriendo):
    // nadie los espera y terminan solos.
    for (const int after : {0, 30, 300, 700, 1200}) {
        window = new CleanupWindow(&state, nullptr, false);
        window->openOn(root, CleanupWindow::Folders);
        QElapsedTimer wait;
        wait.start();
        while (wait.elapsed() < after) {
            QCoreApplication::processEvents(QEventLoop::AllEvents, 10);
            QThread::msleep(5);
        }
        wait.start();
        const bool working = window->isBusy();
        delete window;
        const qint64 closing = wait.elapsed();
        const bool none = CleanupThreads::waitForNone(15000);
        const bool ok = none && closing <= kMaxGapMs;
        failures += ok ? 0 : 1;
        fprintf(stdout, "%s cerrarla a los %d ms (%s): %lld ms, y sus hilos terminan (%d vivos)\n", ok ? "ok  " : "FAIL", after,
                working ? "trabajando" : "lista", static_cast<long long>(closing), CleanupThreads::alive());
    }
    fprintf(stdout, "%s: %d fallas\n", failures == 0 ? "cleanup-freeze ok" : "cleanup-freeze FALLO", failures);
    return failures == 0 ? 0 : 1;
}

// --ui-probe cleanup-sort: la ventana de Disk Space se estira y sus listas se ordenan por columna.
//  - Una SizeListView interactiva en offscreen: el click en un titulo pide ordenar por esa columna (y el
//    doble click, dos veces), el click en una fila no, y el titulo muestra la mano.
//  - La ventana de limpieza con datos fijos (sin motor ni disco): Folders, Largest files y What changed
//    ordenados por nombre, por peso y de vuelta, con lo "muted" siempre al final de su nivel.
//  - Cada estado de la ventana al tamano minimo, en ingles y en espanol: los botones de la barra de abajo
//    entran enteros, sin pisarse, y el texto de la barra no queda cortado.
int runCleanupSortProbe()
{
    int failures = 0;
    const auto check = [&failures](bool ok, const QString &what) {
        fprintf(stdout, "%s %s\n", ok ? "ok  " : "FAIL", qPrintable(what));
        if (!ok) {
            ++failures;
        }
    };
    const auto settle = []() {
        for (int i = 0; i < 5; ++i) {
            QCoreApplication::sendPostedEvents();
            QCoreApplication::processEvents();
        }
    };

    // ---- La lista sola: clicks en el encabezado.
    {
        QWidget host;
        auto *layout = new QVBoxLayout(&host);
        layout->setContentsMargins(0, 0, 0, 0);
        auto *list = new SizeListView(&host);
        list->setTree(false);
        list->setColumns(QStringLiteral("Name"), {{QStringLiteral("Size"), 84, SizeListColumn::Kind::Size},
                                                  {QStringLiteral("Modified"), 72, SizeListColumn::Kind::Text}});
        QList<SizeListRow> rows;
        for (int i = 0; i < 3; ++i) {
            SizeListRow row;
            row.id = QStringLiteral("r%1").arg(i);
            row.name = QStringLiteral("file%1.bin").arg(i);
            row.cells = {QStringLiteral("1.00 GB"), QStringLiteral("3 d")};
            rows.append(row);
        }
        list->setRows(rows);
        layout->addWidget(list);
        host.resize(600, 200);
        host.show();
        settle();
        QList<int> requested;
        QObject::connect(list, &SizeListView::sortRequested, [&requested](int column) { requested.append(column); });
        QWidget *viewport = list->viewport();
        const auto press = [viewport](QEvent::Type type, const QPoint &pos) {
            QMouseEvent event(type, QPointF(pos), viewport->mapToGlobal(QPointF(pos)), Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);
            QCoreApplication::sendEvent(viewport, &event);
        };
        const int headerY = SizeListView::kHeaderHeight / 2;
        const int width = viewport->width();
        // Columnas contra el borde derecho: Modified termina en width-16, Size 12 + 72 antes.
        const int modifiedX = width - 16 - 10;
        const int sizeX = width - 16 - 72 - 12 - 10;
        check(list->headerColumnAt(30) == SizeListView::kNameColumn && list->headerColumnAt(sizeX) == 0
                  && list->headerColumnAt(modifiedX) == 1 && list->headerColumnAt(width - 4) == SizeListView::kNoColumn,
              QStringLiteral("cada zona del encabezado es su columna (nombre, Size, Modified; el margen, ninguna)"));
        press(QEvent::MouseButtonPress, QPoint(30, headerY));
        press(QEvent::MouseButtonPress, QPoint(sizeX, headerY));
        press(QEvent::MouseButtonPress, QPoint(modifiedX, headerY));
        check(requested == QList<int>({SizeListView::kNameColumn, 0, 1}),
              QStringLiteral("un click en cada titulo pide ordenar por esa columna"));
        requested.clear();
        press(QEvent::MouseButtonPress, QPoint(30, SizeListView::kHeaderHeight + SizeListView::kRowHeight / 2));
        check(requested.isEmpty() && list->selectedIds() == QStringList({QStringLiteral("r0")}),
              QStringLiteral("un click en una fila la elige y no ordena"));
        press(QEvent::MouseButtonPress, QPoint(sizeX, headerY));
        press(QEvent::MouseButtonDblClick, QPoint(sizeX, headerY));
        check(requested == QList<int>({0, 0}), QStringLiteral("dos clicks rapidos en un titulo son dos pedidos"));
        QMouseEvent move(QEvent::MouseMove, QPointF(sizeX, headerY), viewport->mapToGlobal(QPointF(sizeX, headerY)), Qt::NoButton,
                         Qt::NoButton, Qt::NoModifier);
        QCoreApplication::sendEvent(viewport, &move);
        check(viewport->cursor().shape() == Qt::PointingHandCursor, QStringLiteral("el titulo muestra la mano"));
        list->setSort(1, false);
        check(list->sortColumn() == 1 && !list->sortDescending(), QStringLiteral("setSort guarda columna y sentido"));
        list->setInteractive(false);
        requested.clear();
        press(QEvent::MouseButtonPress, QPoint(sizeX, headerY));
        check(requested.isEmpty(), QStringLiteral("sin interaccion (captura, borrando) el encabezado no ordena"));
    }

    // ---- Un texto con el lugar justo no se recorta (con el tamano de interfaz 1 o 2 los anchos tienen
    // decimales; correr la sonda tambien con --ui-scale 1).
    {
        QWidget host;
        auto *label = new ElidedLabel(&host);
        label->setObjectName(QStringLiteral("meterText"));
        host.show();
        int cut = 0;
        QString firstCut;
        const QStringList texts = {QStringLiteral("C:\\Users\\lega\\AppData\\Local\\Temp\\work\\C--Portable-LGA-ShotDocs"),
                                   QStringLiteral("C:\\Users\\lega\\AppData\\Local\\UA Midi Control"),
                                   QStringLiteral("C:\\Users\\lega\\AppData\\Local\\npm-cache"),
                                   QStringLiteral("C:\\$Recycle.Bin\\S-1-5-21-1907397018-2288654118-380003385-1001"),
                                   QStringLiteral("Scanned today 12:41 · 4.69 M files · 7 s")};
        for (int extra = 0; extra < 40; ++extra) {
            for (const QString &base : texts) {
                const QString text = base + QString(extra, QLatin1Char('x'));
                label->setText(text);
                label->resize(label->sizeHint());
                if (label->shownText() != text) {
                    ++cut;
                    firstCut = firstCut.isEmpty() ? text : firstCut;
                }
            }
        }
        check(cut == 0, QStringLiteral("un texto en el ancho de su sizeHint no se recorta (%1 de 200 cortados%2)")
                            .arg(cut)
                            .arg(firstCut.isEmpty() ? QString() : QStringLiteral(": ") + firstCut));
    }

    // ---- La ventana con datos fijos.
    const auto namesInOrder = [](const QList<SizeListRow> &rows, bool descending) {
        // Hermanos de cada nivel (las filas "muted" no cuentan): cada uno respecto del anterior del mismo nivel.
        QHash<int, QString> last;
        for (const SizeListRow &row : rows) {
            for (auto it = last.begin(); it != last.end();) {
                it = it.key() > row.depth ? last.erase(it) : std::next(it);
            }
            if (row.muted) {
                continue;
            }
            if (last.contains(row.depth)) {
                const int order = QString::compare(last.value(row.depth), row.name, Qt::CaseInsensitive);
                if (descending ? order < 0 : order > 0) {
                    return false;
                }
            }
            last.insert(row.depth, row.name);
        }
        return true;
    };
    const auto mutedLast = [](const QList<SizeListRow> &rows) {
        // Una fila "muted" cierra su nivel: la que sigue es de un nivel de arriba (o no hay).
        for (int i = 0; i + 1 < rows.size(); ++i) {
            if (rows.at(i).muted && rows.at(i + 1).depth >= rows.at(i).depth && !rows.at(i + 1).muted) {
                return false;
            }
        }
        return true;
    };
    const auto ids = [](const QList<SizeListRow> &rows) {
        QStringList out;
        for (const SizeListRow &row : rows) {
            out.append(row.id);
        }
        return out;
    };
    {
        DiskState state(nullptr);
        CleanupWindow window(&state, nullptr, true);
        window.applyFixture(QStringLiteral("folders"));
        SizeListView *folders = window.listForTab(CleanupWindow::Folders);
        const QStringList bySize = ids(folders->rows());
        check(folders->rows().size() > 5 && folders->sortColumn() == 0 && folders->sortDescending(),
              QStringLiteral("Folders arranca ordenada por Size, de mayor a menor (%1 filas)").arg(folders->rows().size()));
        window.sortList(CleanupWindow::Folders, SizeListView::kNameColumn);
        check(folders->sortColumn() == SizeListView::kNameColumn && !folders->sortDescending() && namesInOrder(folders->rows(), false)
                  && mutedLast(folders->rows()) && folders->rows().size() == bySize.size(),
              QStringLiteral("Folders por nombre: A-Z en cada nivel, lo gris al final, las mismas filas"));
        window.sortList(CleanupWindow::Folders, SizeListView::kNameColumn);
        check(folders->sortDescending() && namesInOrder(folders->rows(), true) && mutedLast(folders->rows()),
              QStringLiteral("Folders, segundo click en Name: Z-A"));
        window.sortList(CleanupWindow::Folders, 0);
        check(ids(folders->rows()) == bySize && folders->sortDescending(), QStringLiteral("Folders, de vuelta a Size: el orden de fabrica"));
        window.sortList(CleanupWindow::Folders, 0);
        QStringList reversedTop;
        for (const SizeListRow &row : folders->rows()) {
            if (row.depth == 0 && !row.muted) {
                reversedTop.prepend(row.id);
            }
        }
        QStringList top;
        for (const QString &id : bySize) {
            for (const SizeListRow &row : folders->rows()) {
                if (row.id == id && row.depth == 0 && !row.muted) {
                    top.append(id);
                }
            }
        }
        check(!folders->sortDescending() && reversedTop == top, QStringLiteral("Folders, segundo click en Size: de menor a mayor"));
        window.sortList(CleanupWindow::Folders, 3);
        check(folders->sortColumn() == 3 && folders->sortDescending() && mutedLast(folders->rows()),
              QStringLiteral("Folders por Modified: lo mas nuevo primero"));
        window.sortList(CleanupWindow::Folders, 9);
        check(folders->sortColumn() == 3, QStringLiteral("una columna que no existe no cambia nada"));

        // Escaneando no hay Modified: se ve Size, y un click en Size invierte lo que se ve.
        window.applyFixture(QStringLiteral("scanning"));
        check(folders->sortColumn() == 0 && folders->sortDescending(), QStringLiteral("escaneando, lo ordenado por Modified se ve por Size"));
        window.sortList(CleanupWindow::Folders, 0);
        check(folders->sortColumn() == 0 && !folders->sortDescending(),
              QStringLiteral("escaneando, el primer click en Size invierte lo que se ve"));

        window.applyFixture(QStringLiteral("files"));
        SizeListView *files = window.listForTab(CleanupWindow::Files);
        const int fileCount = int(files->rows().size());
        window.sortList(CleanupWindow::Files, SizeListView::kNameColumn);
        check(fileCount > 3 && namesInOrder(files->rows(), false) && files->rows().size() == fileCount,
              QStringLiteral("Largest files por nombre: A-Z, los mismos %1 archivos").arg(fileCount));

        window.applyFixture(QStringLiteral("changes"));
        SizeListView *changes = window.listForTab(CleanupWindow::Changes);
        const QStringList byChange = ids(changes->rows());
        // Agrupado por zona: las zonas A-Z entre si y las carpetas de cada una por su ruta relativa (lo gris
        // va antes del nombre). "Elsewhere" cierra la lista, fuera del orden.
        const auto changeNames = [](const QList<SizeListRow> &rows) {
            QList<SizeListRow> named;
            for (SizeListRow row : rows) {
                if (row.id == QLatin1String("elsewhere")) {
                    continue;
                }
                row.name = row.prefix + row.name;
                named.append(row);
            }
            return named;
        };
        const auto zoneCount = [](const QList<SizeListRow> &rows) {
            int count = 0;
            for (const SizeListRow &row : rows) {
                count += row.heading && row.depth == 0 ? 1 : 0;
            }
            return count;
        };
        const QList<SizeListRow> &grouped = changes->rows();
        check(zoneCount(grouped) == 5 && grouped.first().heading && grouped.last().id == QLatin1String("elsewhere"),
              QStringLiteral("What changed: agrupado en zonas, con \"Elsewhere\" al final (%1 zonas)").arg(zoneCount(grouped)));
        window.sortList(CleanupWindow::Changes, SizeListView::kNameColumn);
        check(byChange.size() > 2 && namesInOrder(changeNames(changes->rows()), false), QStringLiteral("What changed por carpeta: A-Z"));
        window.sortList(CleanupWindow::Changes, 0);
        check(ids(changes->rows()) == byChange, QStringLiteral("What changed por Change: lo que mas crecio primero, como de fabrica"));
        window.sortList(CleanupWindow::Changes, 1);
        check(changes->sortColumn() == 1 && changes->rows().size() == byChange.size(), QStringLiteral("What changed por Size now"));

        // Las zonas se pliegan, y zonas y carpetas se eligen (lo que no es una carpeta, no).
        const auto closedZones = [](const QList<SizeListRow> &rows) {
            int count = 0;
            for (const SizeListRow &row : rows) {
                count += row.expander == SizeListRow::Expander::Closed ? 1 : 0;
            }
            return count;
        };
        bool pickable = true;
        QString firstOpen;
        for (const SizeListRow &row : changes->rows()) {
            const bool folder = !row.id.startsWith(QLatin1String("rest:")) && row.id != QLatin1String("elsewhere");
            pickable = pickable && row.selectable == folder;
            if (firstOpen.isEmpty() && row.expander == SizeListRow::Expander::Open) {
                firstOpen = row.id;
            }
        }
        check(pickable && !firstOpen.isEmpty() && closedZones(changes->rows()) == 0,
              QStringLiteral("What changed: zonas y carpetas se eligen, y las zonas de pocas filas vienen desplegadas"));
        emit changes->expanderClicked(firstOpen);
        check(closedZones(changes->rows()) == 1 && changes->rows().size() < byChange.size(),
              QStringLiteral("What changed: una zona plegada esconde sus carpetas (%1 de %2 filas)").arg(changes->rows().size()).arg(byChange.size()));
        emit changes->expanderClicked(firstOpen);
        check(changes->rows().size() == byChange.size(), QStringLiteral("What changed: desplegarla las trae de vuelta"));
    }

    // ---- Al tamano minimo, en los dos idiomas.
    const I18n::Language before = I18n::language();
    for (const I18n::Language language : {I18n::Language::English, I18n::Language::Spanish}) {
        I18n::setLanguage(language);
        const QString lang = language == I18n::Language::Spanish ? QStringLiteral("es") : QStringLiteral("en");
        for (const QString &fixture : CleanupWindow::fixtureStates()) {
            DiskState state(nullptr);
            CleanupWindow window(&state, nullptr, true);
            window.applyFixture(fixture);
            window.setMinimumSize(0, 0);
            window.setFixedSize(CleanupWindow::kMinWidth, CleanupWindow::kMinHeight);
            window.show();
            settle();
            auto *bar = window.findChild<QFrame *>(QStringLiteral("actionBar"));
            QList<QWidget *> parts;
            for (QWidget *child : bar->findChildren<QWidget *>(QString(), Qt::FindDirectChildrenOnly)) {
                if (child->isVisible()) {
                    parts.append(child);
                }
            }
            std::sort(parts.begin(), parts.end(), [](QWidget *a, QWidget *b) { return a->x() < b->x(); });
            bool fits = !parts.isEmpty() && parts.last()->geometry().right() < bar->width() - 8;
            QString squeezed;
            for (int i = 0; i < parts.size(); ++i) {
                QWidget *part = parts.at(i);
                const int wanted = qobject_cast<QLabel *>(part) ? part->minimumSizeHint().width() : part->sizeHint().width();
                if (part->width() < wanted) {
                    fits = false;
                    squeezed += QStringLiteral(" %1(%2<%3)").arg(part->objectName()).arg(part->width()).arg(wanted);
                }
                if (i > 0 && parts.at(i - 1)->geometry().right() >= part->x()) {
                    fits = false;
                }
            }
            check(fits, QStringLiteral("%1, %2 al minimo (%3x%4): la barra de abajo entra entera%5")
                            .arg(fixture, lang)
                            .arg(CleanupWindow::kMinWidth)
                            .arg(CleanupWindow::kMinHeight)
                            .arg(squeezed));
        }
    }
    I18n::setLanguage(before);

    // ---- La ventana de verdad (sin abrirla en un disco): estirable, con su minimo.
    {
        DiskState state(nullptr);
        CleanupWindow window(&state, nullptr, false);
        check(window.minimumSize() == QSize(CleanupWindow::kMinWidth, CleanupWindow::kMinHeight)
                  && window.maximumSize().width() > CleanupWindow::kWidth && window.size() == QSize(CleanupWindow::kWidth, CleanupWindow::kHeight),
              QStringLiteral("la ventana se estira: minimo %1x%2, arranca en %3x%4")
                  .arg(CleanupWindow::kMinWidth)
                  .arg(CleanupWindow::kMinHeight)
                  .arg(CleanupWindow::kWidth)
                  .arg(CleanupWindow::kHeight));
    }

    fprintf(stdout, "%s: %d fallas\n", failures == 0 ? "cleanup-sort ok" : "cleanup-sort FALLO", failures);
    return failures == 0 ? 0 : 1;
}

int runDiskReminderProbe()
{
    int failures = 0;
    int checks = 0;
    const auto check = [&](bool ok, const char *what) {
        ++checks;
        fprintf(stdout, "%s %s\n", ok ? "ok  " : "FAIL", what);
        failures += !ok;
    };
    MemorySettingsStore store;
    HostOptions options;
    options.automatedRun = true;
    ModuleHost host({}, &store, options);
    ModuleContextImpl context(&host, QStringLiteral("diskSpace"), QStringLiteral("Disk Space"), 1);
    DiskSpaceModule module(context);
    DiskState &state = *module.state();
    DriveInfo drive = probeDrive();
    state.addDiskWatch(drive.root, drive.name);
    state.setDiskThreshold(drive.root, 250, DiskWatch::Unit::GB);
    state.setDriveReadings({drive}, {}, true, QDateTime::currentDateTime());
    const QDateTime now(QDate(2026, 10, 11), QTime(12, 0));
    QWidget canvas;
    canvas.setAttribute(Qt::WA_DontShowOnScreen);
    DiskReminderToast toast(drive, state.diskWatches().first(), 15, &canvas);
    auto *edit = toast.findChild<QLineEdit *>(QStringLiteral("reminderThreshold"));
    auto *time = toast.findChild<QComboBox *>(QStringLiteral("reminderTime"));
    auto *save = toast.findChild<QPushButton *>(QStringLiteral("reminderSave"));
    auto *cleanup = toast.findChild<QPushButton *>(QStringLiteral("reminderCleanup"));
    auto *error = toast.findChild<QLabel *>(QStringLiteral("reminderError"));
    check(edit && time && save && cleanup && error, "el aviso construye los controles reales");
    if (!edit || !time || !save || !cleanup || !error) {
        return 1;
    }
    check(toast.width() == 352 && save->height() == 34 && cleanup->height() == 34, "aviso compacto y botones de 34");
    check(edit->mapTo(&toast, QPoint()).y() == time->mapTo(&toast, QPoint()).y(), "tiempo y minimo en la misma fila");
    check(save->mapTo(&toast, QPoint()).x() == time->mapTo(&toast, QPoint()).x()
              && cleanup->mapTo(&toast, QPoint()).x() == edit->mapTo(&toast, QPoint()).x()
              && save->width() == time->width() && cleanup->width() == edit->width(),
          "botones y campos alineados y del mismo ancho");
    check(edit->focusPolicy() == Qt::ClickFocus && time->focusPolicy() == Qt::NoFocus
              && save->focusPolicy() == Qt::NoFocus, "solo el campo editable toma teclado por click");
#ifdef Q_OS_WIN
    check(QFontInfo(edit->font()).family() == QLatin1String("Segoe UI"), "el aviso usa Segoe UI, como el diseno aprobado");
#endif
    check(toast.unit() == DiskWatch::Unit::GB && time->currentData().toInt() == 15 && edit->text() == QLatin1String("250"),
          "se heredan unidad, minimo y recordatorio");
    QWheelEvent wheel(QPointF(80, 16), QPointF(80, 16), QPoint(), QPoint(0, -120),
                      Qt::NoButton, Qt::NoModifier, Qt::ScrollUpdate, false);
    QApplication::sendEvent(time, &wheel);
    check(time->currentData().toInt() == 15, "la rueda sobre el desplegable no cambia el plazo");
    int saved = 0;
    QObject::connect(&toast, &DiskReminderToast::reminderRequested, &canvas, [&](int minutes, int value) {
        check(module.saveReminder(drive.root, minutes, value, toast.unit(), now), "el modulo acepta el guardado valido");
        ++saved;
    });
    edit->setText(QStringLiteral("180"));
    time->setCurrentIndex(time->findData(60));
    check(state.diskWatches().first().value == 250 && !state.alertState(drive.root).snoozedUntil.isValid(),
          "editar no cambia ajustes ni aplaza avisos");
    save->click();
    check(saved == 1 && state.diskWatches().first().value == 180 && state.diskWatches().first().unit == DiskWatch::Unit::GB,
          "Guardar conserva GB y aplica 180 al disco correcto");
    check(state.alertState(drive.root).snoozedUntil == now.addSecs(3600) && state.remindMinutes() == 15,
          "la hora elegida aplaza solo este aviso, no el intervalo general");
    DiskState reloaded(&context);
    check(reloaded.diskWatches().first().value == 180 && reloaded.alertState(drive.root).snoozedUntil == now.addSecs(3600),
          "minimo y proximo aviso sobreviven al reinicio");
    for (const QString &invalid : {QString(), QStringLiteral("0"), QStringLiteral("-1"), QStringLiteral("1.5"),
                                  QStringLiteral("abc"), QStringLiteral("100001")}) {
        edit->setText(invalid);
        save->click();
        check(saved == 1 && !error->isHidden() && state.diskWatches().first().value == 180, "un minimo invalido muestra error y no guarda");
    }
    edit->setText(QStringLiteral("100000"));
    save->click();
    check(saved == 2 && error->isHidden() && state.diskWatches().first().value == 100000, "el maximo GB valido se guarda y limpia el error");
    edit->setText(QStringLiteral("150"));
    toast.findChild<QPushButton *>(QStringLiteral("reminderClose"))->click();
    check(saved == 2 && state.diskWatches().first().value == 100000, "cerrar con X no guarda lo escrito");
    int cleanups = 0;
    QObject::connect(&toast, &DiskReminderToast::cleanupRequested, &canvas, [&]() { ++cleanups; });
    if (cleanup->isEnabled()) {
        cleanup->click();
        check(cleanups == 1 && saved == 2, "Liberar espacio solicita apertura, sin guardar el minimo");
    }
    state.setDiskThreshold(drive.root, 10, DiskWatch::Unit::Percent);
    check(!module.saveReminder(drive.root, 15, 250, DiskWatch::Unit::GB, now) && state.diskWatches().first().value == 10,
          "un aviso viejo no sobrescribe una unidad cambiada desde el panel");
    DiskReminderToast percent(drive, state.diskWatches().first(), 30, &canvas);
    auto *pctEdit = percent.findChild<QLineEdit *>(QStringLiteral("reminderThreshold"));
    auto *pctSave = percent.findChild<QPushButton *>(QStringLiteral("reminderSave"));
    int pctSaved = 0;
    QObject::connect(&percent, &DiskReminderToast::reminderRequested, &canvas, [&](int minutes, int value) {
        check(module.saveReminder(drive.root, minutes, value, percent.unit(), now), "guardar porcentaje valido");
        ++pctSaved;
    });
    pctEdit->setText(QStringLiteral("100"));
    pctSave->click();
    check(pctSaved == 0 && state.diskWatches().first().value == 10, "100 por ciento se rechaza");
    pctEdit->setText(QStringLiteral("5"));
    pctSave->click();
    check(pctSaved == 1 && state.diskWatches().first().unit == DiskWatch::Unit::Percent && state.diskWatches().first().value == 5,
          "el aviso permite editar porcentaje sin convertir a GB");
    check(!module.saveReminder(QStringLiteral("Z:/"), 15, 10, DiskWatch::Unit::GB, now)
              && !module.saveReminder(drive.root, 7, 10, DiskWatch::Unit::Percent, now)
              && !module.saveReminder(drive.root, 15, 0, DiskWatch::Unit::Percent, now),
          "el modulo rechaza disco ajeno, plazo invalido y minimo fuera de rango");
    state.removeDiskWatch(drive.root);
    check(!module.saveReminder(drive.root, 15, 5, DiskWatch::Unit::Percent, now), "un disco retirado no se vuelve a agregar al guardar");
    DiskReminderToast topLevel(drive, DiskWatch{drive.root, 250, DiskWatch::Unit::GB, {}}, 15);
    topLevel.setAttribute(Qt::WA_DeleteOnClose, false);
    check(!topLevel.isVisible() && topLevel.testAttribute(Qt::WA_ShowWithoutActivating)
              && topLevel.windowType() == Qt::Tool, "construir el aviso no lo muestra y configura apertura sin activar");
#ifdef Q_OS_MACOS
    check(topLevel.testAttribute(Qt::WA_MacAlwaysShowToolWindow), "el aviso sigue visible con la app inactiva en macOS");
#endif
    topLevel.move(100, 100);
    topLevel.show();
    QApplication::processEvents();
    const int bottom = topLevel.y() + topLevel.height();
    auto *topEdit = topLevel.findChild<QLineEdit *>(QStringLiteral("reminderThreshold"));
    topEdit->setText(QStringLiteral("0"));
    topLevel.findChild<QPushButton *>(QStringLiteral("reminderSave"))->click();
    QApplication::processEvents();
    check(topLevel.y() + topLevel.height() == bottom, "el error crece hacia arriba sin sacar los botones de pantalla");
    topEdit->setText(QStringLiteral("180"));
    QKeyEvent enter(QEvent::KeyPress, Qt::Key_Return, Qt::NoModifier);
    QApplication::sendEvent(topEdit, &enter);
    check(topEdit->text() == QLatin1String("180") && saved == 2, "Enter conserva el borrador sin guardar el recordatorio");
    QKeyEvent escape(QEvent::KeyPress, Qt::Key_Escape, Qt::NoModifier);
    QApplication::sendEvent(topEdit, &escape);
    check(topEdit->text() == QLatin1String("250") && topLevel.y() + topLevel.height() == bottom,
          "Escape restaura el minimo inicial y mantiene el borde inferior");
    topLevel.close();
    fprintf(stdout, "disk-reminder: %d/%d comprobaciones, %d fallas\n", checks - failures, checks, failures);
    return failures ? 1 : 0;
}

// D-77: la ventana que se suelta en la bandeja y se rearma vuelve igual (pagina, scroll, ayuda abierta), y no se
// suelta con algo a medio hacer en un panel (el editor de App Toggle abierto).
int runWindowReleaseProbe()
{
    MemorySettingsStore store;
    HostOptions options;
    options.captureMode = true;
    ModuleHost host(ModuleRegistry::all(), &store, options);
    if (!canvasFixture(host, QString())) {
        fprintf(stderr, "window-release: no se pudo preparar la ventana\n");
        return 1;
    }
    for (const ModuleDescriptor &d : host.descriptors()) {
        if (canvasOff(d.id) && !enable(host, d.id, QString())) {
            fprintf(stderr, "window-release: %s no se pudo prender\n", qPrintable(d.id));
            return 1;
        }
    }
    int checks = 0;
    int failures = 0;
    const auto check = [&](bool ok, const QString &what) {
        ++checks;
        failures += ok ? 0 : 1;
        fprintf(stdout, "%s %s\n", ok ? "ok  " : "FAIL", qPrintable(what));
    };
    const auto visibleScroll = [](MainWindow &window) -> QScrollArea * {
        for (QScrollArea *candidate : window.findChildren<QScrollArea *>(QStringLiteral("pane"))) {
            if (candidate->isVisibleTo(&window)) return candidate;
        }
        return nullptr;
    };
    const auto makeWindow = [](ModuleHost &h) {
        auto *window = new MainWindow(&h, MainWindow::Mode::Capture, nullptr);
        window->setAttribute(Qt::WA_DontShowOnScreen, true);
        window->setFixedSize(MainWindow::kWidth, 420); // corta: casi todas las paginas desplazan
        window->show();
        return window;
    };

    // 1. Una pagina con barra, desplazada a la mitad y con la ayuda abierta.
    MainWindow *first = makeWindow(host);
    QString page;
    int value = 0;
    for (const ModuleDescriptor &d : host.descriptors()) {
        first->selectPage(d.id);
        settle(*first);
        QScrollArea *scroll = visibleScroll(*first);
        if (scroll && scroll->verticalScrollBar()->maximum() > 80) {
            first->setHelpOpen(true);
            settle(*first);
            value = scroll->verticalScrollBar()->maximum() / 2;
            scroll->verticalScrollBar()->setValue(value);
            page = d.id;
            break;
        }
    }
    check(!page.isEmpty(), QStringLiteral("hay una pagina con barra a 420 px (%1)").arg(page));
    const MainWindow::ViewState saved = first->viewState();
    check(saved.page == page, QStringLiteral("viewState guarda la pagina (%1)").arg(saved.page));
    check(saved.scroll.value(page) == value, QStringLiteral("viewState guarda el scroll (%1 = %2)").arg(saved.scroll.value(page)).arg(value));
    check(saved.helpOpen, QStringLiteral("viewState guarda la ayuda abierta"));
    check(!first->hasUnsavedWork(), QStringLiteral("sin editores abiertos no hay trabajo pendiente"));
    delete first;

    // 2. La ventana nueva vuelve igual.
    MainWindow *second = makeWindow(host);
    second->restoreViewState(saved);
    settle(*second);
    QScrollArea *scroll = visibleScroll(*second);
    check(second->currentPage() == page, QStringLiteral("vuelve a la pagina (%1)").arg(second->currentPage()));
    check(scroll && qAbs(scroll->verticalScrollBar()->value() - value) <= 1,
          QStringLiteral("vuelve al scroll (%1 = %2)").arg(scroll ? scroll->verticalScrollBar()->value() : -1).arg(value));
    check(second->helpOpen(), QStringLiteral("vuelve con la ayuda abierta"));
    // Salir de la pagina y volver: el scroll ya no se repone a la fuerza (lo maneja el usuario).
    second->selectPage(MainWindow::kGeneral);
    settle(*second);
    check(second->viewState().scroll.value(MainWindow::kGeneral, 0) == 0, QStringLiteral("General sigue arriba"));
    delete second;

    // 3. Con el editor de App Toggle abierto, la ventana tiene trabajo pendiente y no se suelta.
    if (!enable(host, QStringLiteral("appToggle"), QStringLiteral("editor"))) {
        check(false, QStringLiteral("App Toggle acepta el estado editor"));
    } else {
        MainWindow *third = makeWindow(host);
        third->selectPage(QStringLiteral("appToggle"));
        settle(*third);
        check(third->hasUnsavedWork(), QStringLiteral("el editor abierto de App Toggle es trabajo pendiente"));
        delete third;
    }
    fprintf(stdout, "window-release: %d/%d comprobaciones, %d fallas\n", checks - failures, checks, failures);
    return failures ? 1 : 0;
}

// Cada pagina de la ventana, con su alto real y con uno corto que obliga a desplazar: ningun texto de
// varias lineas ni control puede quedar mas bajo de lo que necesita. Si el contenido no entra, la pagina
// tiene que mostrar la barra, no aplastar lo que tiene adentro.
int runPageFitProbe()
{
    MemorySettingsStore store;
    HostOptions options;
    options.captureMode = true;
    ModuleHost host(ModuleRegistry::all(), &store, options);
    if (!canvasFixture(host, QString())) {
        fprintf(stderr, "page-fit: no se pudo preparar la ventana\n");
        return 1;
    }
    for (const ModuleDescriptor &d : host.descriptors()) {
        if (canvasOff(d.id) && !enable(host, d.id, QString())) {
            fprintf(stderr, "page-fit: %s no se pudo prender\n", qPrintable(d.id));
            return 1;
        }
    }
    QStringList pages{MainWindow::kGeneral};
    for (const ModuleDescriptor &d : host.descriptors()) pages << d.id;

    int failures = 0;
    const I18n::Language before = I18n::language();
    for (const I18n::Language language : {I18n::Language::English, I18n::Language::Spanish})
    for (const int height : {MainWindow::kHeight, 420}) {
        I18n::setLanguage(language);
        MainWindow window(&host, MainWindow::Mode::Capture, nullptr);
        window.setAttribute(Qt::WA_DontShowOnScreen, true);
        window.setFixedSize(MainWindow::kWidth, height);
        // La fila de actualizaciones con su resultado a la vista es la mas ancha de General.
        UpdateRowState latest;
        latest.kind = UpdateRowState::Kind::Latest;
        latest.version = QStringLiteral(MIGHTYTOOLS_VERSION);
        window.generalPage()->setUpdateState(latest);
        const QString lang = language == I18n::Language::Spanish ? QStringLiteral("es") : QStringLiteral("en");
        for (const QString &page : pages) {
            window.selectPage(page);
            settle(window);
            QScrollArea *scroll = nullptr;
            for (QScrollArea *candidate : window.findChildren<QScrollArea *>(QStringLiteral("pane"))) {
                if (candidate->isVisibleTo(&window)) scroll = candidate;
            }
            if (!scroll || !scroll->widget()) {
                fprintf(stdout, "FAIL %s alto=%d: pagina sin area desplazable\n", qPrintable(page), height);
                ++failures;
                continue;
            }
            QStringList squeezed;
            for (QWidget *child : scroll->widget()->findChildren<QWidget *>()) {
                if (!child->isVisibleTo(scroll->widget()) || child->width() <= 0) continue;
                const int need = child->hasHeightForWidth() ? child->heightForWidth(child->width())
                                                            : child->minimumSizeHint().height();
                // Un alto fijado a proposito (maximo menor que lo que pide) no es un aplastamiento.
                if (need > 0 && child->height() + 1 < need && child->maximumHeight() >= need) {
                    const auto *label = qobject_cast<QLabel *>(child);
                    squeezed << QStringLiteral("%1 '%2' %3<%4")
                                    .arg(QString::fromLatin1(child->metaObject()->className()),
                                         label ? label->text().left(32) : child->objectName())
                                    .arg(child->height())
                                    .arg(need);
                }
            }
            // A lo ancho no hay barra: si el contenido pide mas que el viewport, se corta a la derecha.
            if (scroll->widget()->minimumSizeHint().width() > scroll->viewport()->width()) {
                squeezed << QStringLiteral("ancho minimo %1>%2")
                                .arg(scroll->widget()->minimumSizeHint().width())
                                .arg(scroll->viewport()->width());
            }
            const bool ok = squeezed.isEmpty();
            failures += ok ? 0 : 1;
            QWidget *inner = scroll->widget();
            fprintf(stdout, "%s %s %s alto=%d barra=%d contenido=%d hfw=%d min=%d%s%s\n", ok ? "ok  " : "FAIL", qPrintable(lang),
                    qPrintable(page), height, scroll->verticalScrollBar()->maximum(), inner->height(),
                    inner->hasHeightForWidth() ? inner->heightForWidth(inner->width()) : -1,
                    inner->minimumSizeHint().height(), ok ? "" : " aplastado: ",
                    qPrintable(squeezed.join(QStringLiteral(" | "))));
        }
    }
    I18n::setLanguage(before);
    fprintf(stdout, "%s\n", failures ? "page-fit FALLO" : "page-fit ok");
    return failures ? 1 : 0;
}

// Mouse Buttons: el grabador de "Keys to hold" acepta una tecla sola (Espacio) y el de atajos sigue pidiendo
// Ctrl, Alt o Win. Teclas por el sistema de ventanas (el camino de una tecla de verdad), ventana offscreen.
int runHoldKeysProbe()
{
    int failures = 0;
    const auto check = [&failures](bool ok, const QString &what) {
        fprintf(stdout, "%s %s\n", ok ? "ok  " : "FAIL", qPrintable(what));
        failures += ok ? 0 : 1;
    };
    QWidget host;
    auto *column = new QVBoxLayout(&host);
    auto *hold = new ShortcutRow(QStringLiteral("Keys to hold"), QString(), &host);
    hold->setHoldKeys(true);
    hold->setShortcut({Qt::NoModifier, Qt::Key_A});
    auto *plain = new ShortcutRow(QStringLiteral("Shortcut"), QString(), &host);
    column->addWidget(hold);
    column->addWidget(plain);
    host.show();
    settle(host);
    QList<Shortcut> held;
    QList<Shortcut> shortcuts;
    // Como el panel: lo grabado pasa a ser el valor de la fila (grabar lo mismo otra vez no avisa nada).
    QObject::connect(hold, &ShortcutRow::shortcutRecorded, [&held, hold](const Shortcut &s) {
        held << s;
        hold->setShortcut(s);
    });
    QObject::connect(plain, &ShortcutRow::shortcutRecorded, [&shortcuts](const Shortcut &s) { shortcuts << s; });
    const auto press = [&host](int key, Qt::KeyboardModifiers modifiers, const QString &text = QString()) {
        QWindowSystemInterface::handleKeyEvent(host.windowHandle(), QEvent::KeyPress, key, modifiers, text);
        QWindowSystemInterface::handleKeyEvent(host.windowHandle(), QEvent::KeyRelease, key, modifiers, text);
        QWindowSystemInterface::flushWindowSystemEvents();
        QCoreApplication::processEvents();
    };
    hold->startRecording();
    press(Qt::Key_Shift, Qt::ShiftModifier);
    press(Qt::Key_Space, Qt::ShiftModifier, QStringLiteral(" "));
    check(held.size() == 1 && held.last() == Shortcut{Qt::ShiftModifier, Qt::Key_Space} && !hold->isRecording(),
          QStringLiteral("teclas para mantener: Shift+Espacio se graba"));
    hold->startRecording();
    press(Qt::Key_Space, Qt::NoModifier, QStringLiteral(" "));
    check(held.size() == 2 && held.last() == Shortcut{Qt::NoModifier, Qt::Key_Space}
              && hold->shortcut() == Shortcut{Qt::NoModifier, Qt::Key_Space},
          QStringLiteral("teclas para mantener: Espacio solo, sin modificadores, se graba"));
    hold->startRecording();
    press(Qt::Key_Space, Qt::NoModifier, QStringLiteral(" "));
    check(held.size() == 2 && !hold->isRecording(), QStringLiteral("teclas para mantener: grabar lo mismo no cambia nada"));
    hold->startRecording();
    press(Qt::Key_Tab, Qt::NoModifier);
    check(held.size() == 2 && !hold->isRecording(), QStringLiteral("teclas para mantener: Tab se rechaza con su motivo"));
    hold->startRecording();
    press(Qt::Key_Escape, Qt::NoModifier);
    check(held.size() == 2 && !hold->isRecording(), QStringLiteral("teclas para mantener: Esc cancela sin grabar"));
#ifdef Q_OS_WIN
    // Mantener Win+L no sirve (bloquearia la sesion) y la nota de "reemplaza el atajo de Windows" no es de este grabador.
    hold->startRecording();
    press(Qt::Key_L, Qt::MetaModifier, QStringLiteral("l"));
    check(held.size() == 2 && !hold->isRecording(), QStringLiteral("teclas para mantener: Win+L se rechaza"));
    hold->showWindowsShortcutNote(true);
    hold->setShortcut(Shortcut::fromPortableString(QStringLiteral("Meta+E")));
    QLabel *note = nullptr;
    for (QLabel *label : hold->findChildren<QLabel *>(QStringLiteral("caption"))) {
        if (label->property("windowsShortcutNote").toBool()) note = label;
    }
    // La nota se crea recien cuando hace falta: que no exista tambien es «no se muestra».
    check(!note || !note->isVisibleTo(&host), QStringLiteral("teclas para mantener: Win+E no muestra la nota de Windows"));
    hold->showWindowsShortcutNote(false);
    hold->setShortcut({Qt::NoModifier, Qt::Key_Space});
#endif
    plain->startRecording();
    press(Qt::Key_Space, Qt::ControlModifier, QStringLiteral(" "));
    plain->startRecording();
    press(Qt::Key_A, Qt::NoModifier, QStringLiteral("a"));
    plain->startRecording();
    press(Qt::Key_K, Qt::ControlModifier | Qt::AltModifier);
    check(shortcuts.size() == 1 && shortcuts.last() == Shortcut{Qt::ControlModifier | Qt::AltModifier, Qt::Key_K},
          QStringLiteral("atajos (control): Ctrl+Espacio y A sola se rechazan; Ctrl+Alt+K se graba"));
    fprintf(stdout, "%s: %d fallas\n", failures == 0 ? "hold-keys ok" : "hold-keys FALLO", failures);
    return failures == 0 ? 0 : 1;
}

// El grabador de atajos (ShortcutRow, todas las herramientas): nunca sigue grabando con otra app al
// frente ni con la fila oculta, y sus motivos de rechazo. Teclas mandadas como eventos de Qt a la fila,
// sin entrada real; en una corrida automatizada el grabador no instala el gancho de teclado.
int runRecorderGuardProbe()
{
    int failures = 0;
    const auto check = [&failures](bool ok, const QString &what) {
        fprintf(stdout, "%s %s\n", ok ? "ok  " : "FAIL", qPrintable(what));
        failures += ok ? 0 : 1;
    };
    QWidget window;
    window.setAttribute(Qt::WA_DontShowOnScreen, true);
    auto *column = new QVBoxLayout(&window);
    auto *row = new ShortcutRow(QStringLiteral("Probe"), QStringLiteral("Probe description."), &window);
    column->addWidget(row);
    row->setValidator([](const Shortcut &shortcut) {
        return shortcut.key == Qt::Key_K ? QStringLiteral("Already used by Window Layouts.") : QString();
    });
    window.show();
    settle(window);
    QLabel *caption = nullptr;
    for (QLabel *label : row->findChildren<QLabel *>(QStringLiteral("caption"))) {
        if (!label->property("windowsShortcutNote").toBool() && !caption && label->parentWidget() == row) caption = label;
    }
    // La nota de Windows se crea recien cuando hace falta: se busca en cada control.
    const auto windowsNote = [row]() -> QLabel * {
        for (QLabel *label : row->findChildren<QLabel *>(QStringLiteral("caption"))) {
            if (label->property("windowsShortcutNote").toBool()) return label;
        }
        return nullptr;
    };
    (void)windowsNote; // en mac no se usa
    const auto press = [row](int key, Qt::KeyboardModifiers modifiers, quint32 vk) {
        QKeyEvent event(QEvent::KeyPress, key, modifiers, 0, vk, 0);
        QCoreApplication::sendEvent(row, &event);
    };

    row->startRecording();
    check(row->isRecording(), QStringLiteral("el lapiz arranca la grabacion"));
    QEvent deactivate(QEvent::ApplicationDeactivate);
    QCoreApplication::sendEvent(qApp, &deactivate);
    check(!row->isRecording(), QStringLiteral("pasar a otra app (ApplicationDeactivate) cancela la grabacion"));
    row->startRecording();
    window.hide();
    check(!row->isRecording(), QStringLiteral("ocultar la ventana cancela la grabacion"));
    window.show();
    settle(window);

    row->startRecording();
    press(Qt::Key_K, Qt::ControlModifier | Qt::AltModifier, 'K');
    check(!row->isRecording() && !row->shortcut().isValid() && caption
              && caption->text() == QLatin1String("Already used by Window Layouts."),
          QStringLiteral("sin atajo anterior, el rechazo muestra solo el motivo (sin \"Kept .\"): %1")
              .arg(caption ? caption->text() : QString()));
    row->setShortcut(Shortcut::fromPortableString(QStringLiteral("Ctrl+Alt+J")));
    row->startRecording();
    press(Qt::Key_K, Qt::ControlModifier | Qt::AltModifier, 'K');
    check(caption && caption->text().endsWith(QStringLiteral("Kept Ctrl+Alt+J.")),
          QStringLiteral("con atajo anterior, el rechazo dice cual se conserva: %1").arg(caption ? caption->text() : QString()));
#ifdef Q_OS_WIN
    row->startRecording();
    press(Qt::Key_L, Qt::MetaModifier, 'L');
    check(caption && caption->text().startsWith(QStringLiteral("Windows keeps Win+L")),
          QStringLiteral("Win+L se rechaza: Windows bloquea la sesion antes que nadie"));

    row->showWindowsShortcutNote(true);
    row->setShortcut(Shortcut::fromPortableString(QStringLiteral("Meta+E")));
    check(windowsNote() && windowsNote()->isVisibleTo(&window), QStringLiteral("Win+E: nota neutra de que reemplaza el atajo de Windows"));
    row->setShortcut(Shortcut::fromPortableString(QStringLiteral("Ctrl+Meta+E")));
    check(windowsNote() && !windowsNote()->isVisibleTo(&window), QStringLiteral("Ctrl+Win+E: sin nota (no es Win + una tecla sola)"));
    row->showWindowsShortcutNote(false);
    row->setShortcut(Shortcut::fromPortableString(QStringLiteral("Meta+E")));
    check(windowsNote() && !windowsNote()->isVisibleTo(&window), QStringLiteral("sin la opcion (Nuke Shortcuts, Folder Switch) nunca hay nota"));
    check(Shortcut::fromPortableString(QStringLiteral("Meta+7")).replacesWindowsShortcut()
              && !Shortcut::fromPortableString(QStringLiteral("Meta+F5")).replacesWindowsShortcut()
              && !Shortcut::fromPortableString(QStringLiteral("Shift+Meta+E")).replacesWindowsShortcut(),
          QStringLiteral("regla: Win + letra o numero solos reemplaza; Win+F5 y Shift+Win+E no"));
#else
    check(!Shortcut::fromPortableString(QStringLiteral("Meta+E")).replacesWindowsShortcut(),
          QStringLiteral("mac: ningun atajo cuenta como de Windows"));
#endif
    fprintf(stdout, "recorder-guard %s: %d fallas\n", failures ? "FAIL" : "ok", failures);
    return failures ? 1 : 0;
}

// Animacion del switch (D-64): un click la anima y termina en su lugar; setChecked() del codigo salta
// sin animar (reflejar un estado, capturas). El switch se muestra fuera de pantalla.
int runSwitchAnimProbe()
{
    int failures = 0;
    const auto check = [&failures](bool ok, const char *what) {
        fprintf(stdout, "%s %s\n", ok ? "ok  " : "FAIL", what);
        failures += ok ? 0 : 1;
    };
    const auto waitMs = [](int ms) {
        QElapsedTimer timer;
        timer.start();
        while (timer.elapsed() < ms) {
            QCoreApplication::processEvents(QEventLoop::AllEvents, 10);
            QThread::msleep(5);
        }
    };
    ToggleSwitch toggle;
    toggle.setAttribute(Qt::WA_DontShowOnScreen, true);
    toggle.show();
    // Un click de mouse de verdad (press + release): es el camino del usuario, donde Qt pone
    // blockRefresh y no llama a checkStateSet(). click() publico es otro camino y se prueba aparte.
    const auto mouseClick = [&toggle]() {
        const QPointF center = QRectF(toggle.rect()).center();
        const QPointF global = toggle.mapToGlobal(center);
        QMouseEvent press(QEvent::MouseButtonPress, center, global, Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);
        QMouseEvent release(QEvent::MouseButtonRelease, center, global, Qt::LeftButton, Qt::NoButton, Qt::NoModifier);
        QCoreApplication::sendEvent(&toggle, &press);
        QCoreApplication::sendEvent(&toggle, &release);
    };

    toggle.setChecked(true);
    check(toggle.knobPosition() == 1.0, "setChecked(true) salta al final sin animar");
    toggle.setChecked(false);
    check(toggle.knobPosition() == 0.0, "setChecked(false) salta al principio sin animar");

    mouseClick();
    check(toggle.isChecked(), "el click de mouse prende");
    check(toggle.knobPosition() < 1.0, "justo despues del click la perilla todavia no llego");
    waitMs(60);
    const qreal mid = toggle.knobPosition();
    check(mid > 0.0 && mid < 1.0, "a mitad de camino la perilla esta entre los dos lados");
    waitMs(250);
    check(toggle.knobPosition() == 1.0, "a los 160 ms la perilla llego al final");

    mouseClick();
    waitMs(250);
    check(!toggle.isChecked() && toggle.knobPosition() == 0.0, "el segundo click vuelve al principio");

    // Un panel que refresca apenas se hizo click repite el mismo estado: la animacion sigue.
    mouseClick();
    waitMs(40);
    toggle.setChecked(true);
    const qreal afterRepeat = toggle.knobPosition();
    check(afterRepeat > 0.0 && afterRepeat < 1.0, "setChecked con el mismo destino no corta la animacion");
    waitMs(250);
    check(toggle.knobPosition() == 1.0, "y llega al final igual");

    // Un setChecked al reves en medio de la animacion (un modulo que rechaza) la corta y salta.
    mouseClick();
    waitMs(40);
    toggle.setChecked(true);
    check(toggle.knobPosition() == 1.0, "setChecked contrario a mitad de la animacion salta a su lugar");
    waitMs(250);
    check(toggle.isChecked() && toggle.knobPosition() == 1.0, "y la animacion cortada no vuelve a mover la perilla");

    // Rechazo dentro de toggled durante el click de mouse: queda apagado y dibujado apagado.
    toggle.setChecked(false);
    const QMetaObject::Connection reject =
        QObject::connect(&toggle, &QAbstractButton::toggled, &toggle, [&toggle](bool on) {
            if (on) toggle.setChecked(false);
        });
    mouseClick();
    QObject::disconnect(reject);
    waitMs(250);
    check(!toggle.isChecked() && toggle.knobPosition() == 0.0, "un rechazo dentro de toggled queda dibujado apagado");

    // click() publico (el que usa el texto de SwitchRow) tambien anima y termina en su lugar.
    toggle.click();
    check(toggle.isChecked() && toggle.knobPosition() < 1.0, "click() publico arranca la animacion");
    waitMs(250);
    check(toggle.knobPosition() == 1.0, "click() publico llega al final");

    fprintf(stdout, "%s\n", failures ? "switch-anim FALLO" : "switch-anim ok");
    return failures ? 1 : 0;
}

int runWindowLayoutsEditorScrollProbe()
{
    MemorySettingsStore store;
    HostOptions options;
    options.captureMode = true;
    ModuleHost host(ModuleRegistry::all(), &store, options);
    if (!canvasFixture(host, QStringLiteral("windowLayouts"))) {
        fprintf(stderr, "window-layouts-editor-scroll: no se pudo preparar el resto de la ventana\n");
        return 1;
    }
    if (!enable(host, QStringLiteral("windowLayouts"), QStringLiteral("list"))) {
        fprintf(stderr, "window-layouts-editor-scroll: no se pudo preparar la lista\n");
        return 1;
    }
    auto *module = static_cast<WindowLayoutsModule *>(host.module(QStringLiteral("windowLayouts")));
    for (int i = 0; i < 10; ++i) {
        WindowLayout layout;
        layout.name = QStringLiteral("Extra %1").arg(i + 1);
        layout.shortcut = Shortcut::fromPortableString(QStringLiteral("Ctrl+Alt+%1").arg(QChar(char('A' + i))));
        layout.enabled = false;
        QString error;
        if (!module->saveLayout(layout, &error)) {
            fprintf(stderr, "window-layouts-editor-scroll: fixture %d: %s\n", i + 1, qPrintable(error));
            return 1;
        }
    }
    MainWindow window(&host, MainWindow::Mode::Capture, nullptr);
    window.setAttribute(Qt::WA_DontShowOnScreen, true);
    window.selectPage(QStringLiteral("windowLayouts"));
    settle(window);
    QWidget *panelWidget = window.findChild<QWidget *>(QStringLiteral("windowLayoutsPanel"));
    if (!panelWidget) {
        fprintf(stderr, "window-layouts-editor-scroll: panel no encontrado\n");
        return 1;
    }
    QScrollArea *scroll = nullptr;
    for (QWidget *parent = panelWidget->parentWidget(); parent; parent = parent->parentWidget()) {
        if (auto *candidate = qobject_cast<QScrollArea *>(parent)) {
            scroll = candidate;
            break;
        }
    }
    if (!scroll) {
        fprintf(stderr, "window-layouts-editor-scroll: scroll no encontrado\n");
        return 1;
    }
    QScrollBar *bar = scroll->verticalScrollBar();
    const int listMaximum = bar->maximum();
    bar->setValue(listMaximum);
    static_cast<WindowLayoutsPanel *>(panelWidget)->showEditorForCapture();
    settle(window);
    QLineEdit *name = panelWidget->findChild<QLineEdit *>(QStringLiteral("ruleField"));
    const bool editorVisible = name && name->isVisibleTo(panelWidget) && name->width() > 100 && name->height() > 10;
    const bool ok = listMaximum > 0 && bar->value() == 0 && bar->maximum() < listMaximum && editorVisible;
    fprintf(stdout, "%s lista=%d editor=%d scroll=%d formulario=%s\n",
            ok ? "window-layouts-editor-scroll ok" : "window-layouts-editor-scroll FALLO",
            listMaximum, bar->maximum(), bar->value(), editorVisible ? "visible" : "oculto");
    return ok ? 0 : 1;
}

// Indice lateral: el estado de cada herramienta, en cada estado de captura y en los dos idiomas, entra
// entero y deja al menos 8 px hasta el switch (en General, hasta el borde de la ficha). Tambien «Off».
int runNavFitProbe()
{
    int failures = 0;
    int checks = 0;
    int tightest = 1000;
    const I18n::Language before = I18n::language();
    for (const I18n::Language language : {I18n::Language::English, I18n::Language::Spanish}) {
        I18n::setLanguage(language);
        const QString lang = language == I18n::Language::Spanish ? QStringLiteral("es") : QStringLiteral("en");
        MemorySettingsStore store;
        HostOptions options;
        options.captureMode = true;
        ModuleHost host(ModuleRegistry::all(), &store, options);
        if (!canvasFixture(host, QString())) {
            fprintf(stderr, "nav-fit: no se pudo preparar la ventana\n");
            return 1;
        }
        for (const ModuleDescriptor &d : host.descriptors()) {
            if (canvasOff(d.id) && !enable(host, d.id, QString())) {
                fprintf(stderr, "nav-fit: %s no se pudo prender\n", qPrintable(d.id));
                return 1;
            }
        }
        MainWindow window(&host, MainWindow::Mode::Capture, nullptr);
        window.setAttribute(Qt::WA_DontShowOnScreen, true);
        settle(window);
        const auto measure = [&](SidebarItem *item, const QString &text, const QString &where) {
            const int slack = item->statusSlack(text);
            tightest = qMin(tightest, slack);
            ++checks;
            if (slack < 8) {
                ++failures;
                fprintf(stdout, "FAIL %s %s '%s' aire=%d\n", qPrintable(lang), qPrintable(where), qPrintable(text), slack);
            }
        };
        SidebarItem *general = nullptr;
        for (SidebarItem *item : window.findChildren<SidebarItem *>()) {
            if (item->id() == MainWindow::kGeneral) general = item;
        }
        for (const UpdateRowState &update : {UpdateRowState{UpdateRowState::Kind::Latest, QStringLiteral(MIGHTYTOOLS_VERSION)},
                                             UpdateRowState{UpdateRowState::Kind::Available, QStringLiteral("10.99")}}) {
            window.setUpdateState(update);
            settle(window);
            if (general) measure(general, general->statusText(), QStringLiteral("general"));
        }
        for (const ModuleDescriptor &d : host.descriptors()) {
            SidebarItem *item = nullptr;
            for (SidebarItem *candidate : window.findChildren<SidebarItem *>()) {
                if (candidate->id() == d.id) item = candidate;
            }
            if (!item) continue;
            measure(item, I18n::trc("tool", "Off"), d.id + QStringLiteral(":off"));
            Module *module = host.module(d.id);
            for (const QString &state : module->captureStates()) {
                if (!module->applyCaptureState(state)) continue;
                emit host.moduleStatusChanged(d.id);
                settle(window);
                measure(item, item->statusText(), d.id + QLatin1Char(':') + state);
            }
        }
    }
    I18n::setLanguage(before);
    fprintf(stdout, "nav-fit: %d/%d estados entran (aire minimo %d px)\n%s\n", checks - failures, checks, tightest,
            failures ? "nav-fit FALLO" : "nav-fit ok");
    return failures ? 1 : 0;
}

// «How it works» (D-73, pedido de Lega del 2026-11-04): cerrada cada vez que se entra a una herramienta y
// sin guardar nada (lo que guardaba v1.52 se borra); un click en la franja o el «?» la abren y la cierran;
// volver a elegir la pagina que se ve o rearmar la ventana no la cierran; en General el «?» esta
// deshabilitado; cambiar un atajo rearma el paso con las teclas nuevas sin cerrarla. Settings en memoria:
// nunca toca settings.ini.
int runHowItWorksProbe()
{
    int failures = 0;
    int checks = 0;
    const auto check = [&](bool ok, const char *what) {
        ++checks;
        failures += ok ? 0 : 1;
        fprintf(stdout, "  %s %s\n", ok ? "ok  " : "FAIL", what);
    };
    MemorySettingsStore store;
    MemorySettingsStore appStore;
    HostOptions options;
    options.captureMode = true;
    ModuleHost host(ModuleRegistry::all(), &store, options);
    if (!canvasFixture(host, QString())) {
        fprintf(stderr, "how-it-works: no se pudo preparar la ventana\n");
        return 1;
    }
    const QString nuke = QStringLiteral("nukeShortcuts");
    // Lo que dejaba v1.52: la ayuda de cada herramienta visitada guardada como abierta.
    const QString oldKey = QStringLiteral("app/howItWorks/") + nuke;
    appStore.setValue(oldKey, true);
    appStore.setValue(QStringLiteral("app/howItWorks/diskSpace"), false);
    appStore.setValue(QStringLiteral("window/x"), 100);
    MainWindow window(&host, MainWindow::Mode::Normal, &appStore);
    window.setAttribute(Qt::WA_DontShowOnScreen, true);
    settle(window);
    check(!appStore.value(oldKey).isValid() && !appStore.value(QStringLiteral("app/howItWorks/diskSpace")).isValid()
              && appStore.value(QStringLiteral("window/x")).toInt() == 100,
          "lo que guardaba v1.52 se borra, y nada mas");
    QAbstractButton *help = window.titleBar()->helpButton();
    check(help && !help->isEnabled(), "en General el «?» esta deshabilitado");
    if (!help) return 1;

    window.selectPage(nuke);
    settle(window);
    check(!window.helpOpen(), "al entrar a una herramienta esta cerrada");
    check(help->isEnabled(), "en una herramienta el «?» esta habilitado");

    HowItWorksStrip *strip = nullptr;
    for (HowItWorksStrip *candidate : window.findChildren<HowItWorksStrip *>()) {
        if (candidate->isVisibleTo(&window)) strip = candidate;
    }
    QAbstractButton *header = strip ? strip->findChild<QAbstractButton *>() : nullptr;
    check(header != nullptr, "la franja de la pagina se encuentra");
    if (!header) return 1;
    header->click();
    settle(window);
    check(window.helpOpen(), "un click en la franja la abre");
    window.selectPage(nuke);
    settle(window);
    check(window.helpOpen(), "volver a elegir la pagina que se ve no la cierra");
    header->click();
    settle(window);
    check(!window.helpOpen(), "otro click en la franja la cierra");
    header->click();
    window.selectPage(MainWindow::kGeneral);
    window.selectPage(nuke);
    settle(window);
    check(!window.helpOpen() && !appStore.value(oldKey).isValid(), "abierta por el usuario, al volver a entrar esta cerrada y no se guardo");

    help->click();
    settle(window);
    check(window.helpOpen(), "el «?» la abre");
    help->click();
    settle(window);
    check(!window.helpOpen(), "el «?» la cierra");
    help->click();
    settle(window);

    const auto firstStep = [&]() {
        for (QLabel *label : strip->findChildren<QLabel *>(QStringLiteral("howStep"))) {
            if (label->isVisibleTo(strip)) return label->text();
        }
        return QString();
    };
    const QString before = firstStep();
    // El atajo se guarda como lo guarda la herramienta prendida: por su contexto (en captura el modulo no
    // escribe settings), que avisa al host y la ventana rearma la franja.
    {
        ModuleContextImpl context(&host, nuke, QStringLiteral("Nuke Shortcuts"), 0);
        context.setValue(NukeShortcutsState::shortcutKey(ShortcutAction::AddKeyframe), QStringLiteral("Ctrl+Alt+K"));
    }
    settle(window);
    const QString after = firstStep();
    // Las teclas van como imagenes "lgakey:<nombre en hex>" (Ui::keycapsHtml).
    const auto key = [](const char *name) { return QStringLiteral("lgakey:") + QString::fromLatin1(QByteArray(name).toHex()) + QLatin1Char('"'); };
    check(before.contains(key("Shift")) && after.contains(key("Alt")) && after.contains(key("K")) && !after.contains(key("Shift")),
          "cambiar el atajo rearma el paso con las teclas nuevas");
    check(window.helpOpen(), "rearmar el texto no la cierra");

    // Otro idioma rearma toda la ventana: la franja y el «?» son objetos nuevos.
    window.rebuildUi();
    settle(window);
    help = window.titleBar()->helpButton();
    check(window.helpOpen() && help->isEnabled(), "rearmar la ventana no la cierra");

    window.selectPage(MainWindow::kGeneral);
    settle(window);
    check(!help->isEnabled(), "de vuelta en General, el «?» se apaga");
    fprintf(stdout, "how-it-works: %d/%d comprobaciones, %d fallas\n%s\n", checks - failures, checks, failures,
            failures ? "how-it-works FALLO" : "how-it-works ok");
    return failures ? 1 : 0;
}

// --ui-probe titlebar-drag: que zonas de la barra de titulo arrancan el arrastre de la ventana. Se mandan
// clicks a la ventana (QWindow), asi Qt elige el destino como con el mouse de verdad, pixel a pixel por la
// mitad de la barra y por filas en varios puntos, y se cuenta TitleBar::dragRequested: todo lo que no es
// un boton tiene que arrastrar; los botones y lo que esta debajo de la barra, no. El soltar va lejos para
// que ningun boton haga click. En offscreen el arrastre en si no ocurre (no hay ventana del sistema).
// Ademas: la ventana de Disk Space translucida (como en mac, WindowFrame::prepare) no deja huecos.
int runTitleBarDragProbe()
{
    int failures = 0;
    int checks = 0;
    const auto check = [&](bool ok, const QString &what) {
        ++checks;
        failures += ok ? 0 : 1;
        fprintf(stdout, "  %s %s\n", ok ? "ok  " : "FAIL", qPrintable(what));
    };
    MemorySettingsStore store;
    MemorySettingsStore appStore;
    HostOptions options;
    options.captureMode = true;
    ModuleHost host(ModuleRegistry::all(), &store, options);
    MainWindow window(&host, MainWindow::Mode::Normal, &appStore);
    window.setAttribute(Qt::WA_DontShowOnScreen, true);
    window.show();
    settle(window);
    QWindow *native = window.windowHandle();
    TitleBar *bar = window.titleBar();
    if (!native || !bar) {
        fprintf(stderr, "titlebar-drag: no hay ventana\n");
        return 1;
    }
    int drags = 0;
    QObject::connect(bar, &TitleBar::dragRequested, [&drags]() { ++drags; });
    // Un click en `p` (coordenadas de la ventana): true si la barra pidio arrastrar.
    const auto clickDrags = [&](const QPoint &p) {
        const int before = drags;
        QMouseEvent press(QEvent::MouseButtonPress, QPointF(p), QPointF(window.mapToGlobal(p)), Qt::LeftButton,
                          Qt::LeftButton, Qt::NoModifier);
        QCoreApplication::sendEvent(native, &press);
        const QPoint away(-60, -60);
        QMouseEvent release(QEvent::MouseButtonRelease, QPointF(away), QPointF(window.mapToGlobal(away)),
                            Qt::LeftButton, Qt::NoButton, Qt::NoModifier);
        QCoreApplication::sendEvent(native, &release);
        return drags > before;
    };

    const QPoint barOrigin = bar->mapTo(&window, QPoint(0, 0));
    QList<QRect> buttons;
    for (QAbstractButton *button : bar->findChildren<QAbstractButton *>()) {
        if (button->isVisible()) {
            buttons << QRect(button->mapTo(&window, QPoint(0, 0)), button->size());
        }
    }
    const auto onButton = [&buttons](const QPoint &p) {
        for (const QRect &r : buttons) {
            if (r.contains(p)) {
                return true;
            }
        }
        return false;
    };
    check(!buttons.isEmpty(), QStringLiteral("la barra tiene %1 botones").arg(buttons.size()));

    // Pixel a pixel por la mitad de la barra: arrastra todo lo que no es boton.
    const int midY = barOrigin.y() + bar->height() / 2;
    int drag = 0;
    int wrong = 0;
    for (int x = barOrigin.x(); x < barOrigin.x() + bar->width(); ++x) {
        const QPoint p(x, midY);
        const bool isDrag = clickDrags(p);
        drag += isDrag ? 1 : 0;
        if (isDrag == onButton(p)) {
            ++wrong;
            if (wrong <= 5) {
                fprintf(stdout, "    x=%d: %s\n", x, isDrag ? "arrastra sobre un boton" : "no arrastra y no es boton");
            }
        }
    }
    check(wrong == 0, QStringLiteral("por la mitad: %1 de %2 px arrastran, %3 mal clasificados")
                          .arg(drag).arg(bar->width()).arg(wrong));

    // Columnas en varios puntos libres (sobre el titulo, en el medio, al lado de cada boton): toda la
    // altura de la barra arrastra, de la fila 0 a la ultima.
    const QLabel *title = bar->findChild<QLabel *>(QStringLiteral("titleBarTitle"));
    QList<int> columns {bar->width() / 2, bar->width() * 3 / 4};
    if (title) {
        columns << title->geometry().center().x();
    }
    for (const QRect &r : buttons) {
        columns << r.left() - barOrigin.x() - 2 << r.right() - barOrigin.x() + 2;
    }
    for (int cx : columns) {
        if (cx < 0 || cx >= bar->width()) {
            continue;
        }
        int bad = 0;
        for (int y = 0; y < bar->height(); ++y) {
            const QPoint p(barOrigin.x() + cx, barOrigin.y() + y);
            if (!onButton(p) && !clickDrags(p)) {
                ++bad;
            }
        }
        check(bad == 0, QStringLiteral("columna x=%1: las %2 filas libres arrastran (%3 no)").arg(cx).arg(bar->height()).arg(bad));
    }
    if (title) {
        check(clickDrags(title->mapTo(&window, title->rect().center())), QStringLiteral("sobre el titulo arrastra"));
    }
    check(!clickDrags(QPoint(bar->width() / 2, barOrigin.y() + bar->height() + 4)),
          QStringLiteral("debajo de la barra no arrastra"));
    check(window.isVisible() && !window.isMinimized(), QStringLiteral("ningun click cerro ni minimizo la ventana"));

    // Disk Space translucida: la raiz ya no pinta el fondo del QSS por su cuenta; tiene que pintarlo
    // CleanupWindow::paintEvent. Ni un pixel transparente en la ventana entera.
    {
        DiskState state(nullptr);
        CleanupWindow cleanup(&state, nullptr, true);
        cleanup.setAttribute(Qt::WA_TranslucentBackground, true);
        settle(cleanup);
        const QImage image = cleanup.grab().toImage().convertToFormat(QImage::Format_ARGB32);
        int holes = 0;
        for (int y = 0; y < image.height(); ++y) {
            const QRgb *line = reinterpret_cast<const QRgb *>(image.constScanLine(y));
            for (int x = 0; x < image.width(); ++x) {
                holes += qAlpha(line[x]) < 255 ? 1 : 0;
            }
        }
        check(!image.isNull() && holes == 0, QStringLiteral("Disk Space translucida: %1 px transparentes de %2x%3")
                                                 .arg(holes).arg(image.width()).arg(image.height()));
    }
    fprintf(stdout, "titlebar-drag: %d/%d comprobaciones, %d fallas\n%s\n", checks - failures, checks, failures,
            failures ? "titlebar-drag FALLO" : "titlebar-drag ok");
    return failures ? 1 : 0;
}

// --ui-probe meetframe-drag: el marco de Meet Frame elige el cursor de cada zona (barrita, botones, bordes,
// esquinas, adentro y afuera) y se mueve y se estira siguiendo al mouse, sin bajar del minimo. En offscreen
// startSystemMove/Resize no existen, asi que corre el arrastre a mano (el de mac) tambien en Windows. Los eventos
// van directo al marco: no prueba que macOS o Windows entreguen el click (eso lo prueba Lega).
int runMeetFrameDragProbe()
{
    int failures = 0;
    int checks = 0;
    const auto check = [&](bool ok, const QString &what) {
        ++checks;
        failures += ok ? 0 : 1;
        fprintf(stdout, "  %s %s\n", ok ? "ok  " : "FAIL", qPrintable(what));
    };
    MeetFrameOverlay frame(false);
    frame.setAttribute(Qt::WA_DontShowOnScreen, true);
    // Chico, para que estirar en libre no llegue al borde de la pantalla (offscreen: 800 x 800).
    const QRect start(60, 80, 460, 280);
    frame.setRegion(start);
    frame.setState(false, 0, QSize(1280, 720), QString());
    frame.show();
    settle(frame);
    const QMargins m = MeetFrameOverlay::frameMargins();
    // Todo en coordenadas de la ventana, relativo al marco: en mac la ventana es un lienzo del tamaño de la
    // pantalla y el marco va adentro.
    const QRect outer = frame.frameRect();
    const QRect inner = outer.marginsRemoved(m);
    const int band = m.left() / 2;
    const QPoint o = outer.topLeft();
    const auto shapeAt = [&](const QPoint &pos) {
        frame.hoverAt(pos);
        return frame.cursorShape();
    };
    const auto name = [](Qt::CursorShape shape) { return QString::number(int(shape)); };
    const auto expect = [&](const QPoint &pos, Qt::CursorShape want, const char *what) {
        const Qt::CursorShape got = shapeAt(pos);
        check(got == want, QStringLiteral("cursor %1 (%2,%3): %4, se esperaba %5").arg(QLatin1String(what)).arg(pos.x()).arg(pos.y())
                                    .arg(name(got), name(want)));
    };
    QWidget *bar = frame.findChild<QWidget *>(QStringLiteral("meetFrameBar"));
    QPushButton *button = bar ? bar->findChild<QPushButton *>() : nullptr;
    if (!bar || !button) {
        fprintf(stderr, "meetframe-drag: no hay barrita\n");
        return 1;
    }
    check(bar->geometry().top() == outer.top() && bar->geometry().left() > outer.left(), QStringLiteral("la barrita va arriba del marco"));
    const QPoint onBar = bar->geometry().topLeft() + QPoint(14, bar->height() / 2);
    expect(onBar, Qt::SizeAllCursor, "barrita");
    expect(button->mapTo(&frame, button->rect().center()), Qt::ArrowCursor, "boton de la barrita");
    expect(QPoint(o.x() + band, inner.center().y()), Qt::SizeHorCursor, "borde izquierdo");
    expect(QPoint(outer.right() - band, inner.center().y()), Qt::SizeHorCursor, "borde derecho");
    expect(QPoint(inner.center().x(), outer.bottom() - band), Qt::SizeVerCursor, "borde de abajo");
    expect(QPoint(inner.center().x(), inner.top() - band), Qt::SizeVerCursor, "borde de arriba");
    expect(QPoint(o.x() + band, inner.top() - band), Qt::SizeFDiagCursor, "esquina de arriba a la izquierda");
    expect(QPoint(outer.right() - band, outer.bottom() - band), Qt::SizeFDiagCursor, "esquina de abajo a la derecha");
    expect(QPoint(outer.right() - band, inner.top() - band), Qt::SizeBDiagCursor, "esquina de arriba a la derecha");
    expect(QPoint(o.x() + band, outer.bottom() - band), Qt::SizeBDiagCursor, "esquina de abajo a la izquierda");
    // Esquinas generosas: en la franja, cerca de la esquina, ya es diagonal; mas lejos, no.
    expect(QPoint(o.x() + band, inner.top() + 15), Qt::SizeFDiagCursor, "borde izquierdo cerca de la esquina de arriba");
    expect(QPoint(inner.left() + 15, outer.bottom() - band), Qt::SizeBDiagCursor, "borde de abajo cerca de la esquina izquierda");
    expect(QPoint(o.x() + band, inner.top() + 60), Qt::SizeHorCursor, "borde izquierdo lejos de la esquina");
    expect(inner.center(), Qt::ArrowCursor, "adentro de la region");
    // Donde el marco quiere el mouse (en mac, donde la ventana no lo deja pasar): borde y barrita, nunca adentro.
    check(!frame.hoverAt(inner.center()), QStringLiteral("adentro de la region el mouse pasa a la app de abajo"));
    check(!frame.hoverAt(QPoint(inner.left() + 2, inner.top() + 2)), QStringLiteral("en la esquina de adentro de la region, tambien"));
    check(frame.hoverAt(QPoint(o.x() + band, inner.center().y())), QStringLiteral("en el borde, el marco toma el mouse"));
    check(frame.hoverAt(onBar), QStringLiteral("en la barrita, el marco toma el mouse"));
    check(!frame.hoverAt(QPoint(outer.right() - 2, o.y() + 6)), QStringLiteral("en el aire al costado de la barrita, pasa"));
    check(!frame.hoverAt(QPoint(-1, -1)), QStringLiteral("afuera del marco, pasa"));
    check(!frame.hoverAt(QPoint(outer.right() + 20, inner.center().y())), QStringLiteral("al lado del marco (en el lienzo), pasa"));
    expect(QPoint(o.x() + band, inner.center().y()), Qt::SizeHorCursor, "borde izquierdo otra vez");
    expect(QPoint(-1, -1), Qt::ArrowCursor, "afuera del marco");
    // Con la app inactiva (offscreen: nunca activa) el boton bajo el mouse recibe la entrada y la salida.
    if (QGuiApplication::applicationState() != Qt::ApplicationActive) {
        frame.hoverAt(button->mapTo(&frame, button->rect().center()));
        check(button->testAttribute(Qt::WA_UnderMouse), QStringLiteral("app inactiva: el boton bajo el mouse queda resaltado"));
        frame.hoverAt(inner.center());
        check(!button->testAttribute(Qt::WA_UnderMouse), QStringLiteral("app inactiva: al salir del boton deja de estar resaltado"));
    }

    // Apretar en `pos` (de la ventana), llevar el mouse `delta` y soltar.
    const auto drag = [&](const QPoint &pos, const QPoint &delta) {
        const QPoint global = frame.mapToGlobal(pos);
        QMouseEvent press(QEvent::MouseButtonPress, QPointF(pos), QPointF(global), Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);
        QCoreApplication::sendEvent(&frame, &press);
        const QPoint half = global + delta / 2;
        QMouseEvent move(QEvent::MouseMove, QPointF(frame.mapFromGlobal(half)), QPointF(half), Qt::NoButton, Qt::LeftButton, Qt::NoModifier);
        QCoreApplication::sendEvent(&frame, &move);
        const QPoint end = global + delta;
        QMouseEvent release(QEvent::MouseButtonRelease, QPointF(frame.mapFromGlobal(end)), QPointF(end), Qt::LeftButton, Qt::NoButton,
                            Qt::NoModifier);
        QCoreApplication::sendEvent(&frame, &release);
        settle(frame);
    };
    // Puntos del marco donde esta ahora (se mueve con cada arrastre).
    const auto right = [&]() { const QRect f = frame.frameRect(); return QPoint(f.right() - band, f.center().y()); };
    const auto left = [&]() { const QRect f = frame.frameRect(); return QPoint(f.left() + band, f.center().y()); };
    const auto bottom = [&]() { const QRect f = frame.frameRect(); return QPoint(f.center().x(), f.bottom() - band); };
    const auto topLeft = [&]() { const QRect f = frame.frameRect(); return QPoint(f.left() + band, f.top() + m.top() - band); };
    const auto bottomRight = [&]() { const QRect f = frame.frameRect(); return QPoint(f.right() - band, f.bottom() - band); };
    const auto barPoint = [&]() { return bar->geometry().topLeft() + QPoint(14, bar->height() / 2); };
    const auto rectText = [](const QRect &r) { return QStringLiteral("%1,%2 %3x%4").arg(r.x()).arg(r.y()).arg(r.width()).arg(r.height()); };
    const auto expectRegion = [&](const QRect &want, const char *what) {
        const QRect got = frame.region();
        check(got == want, QStringLiteral("%1: %2, se esperaba %3").arg(QLatin1String(what), rectText(got), rectText(want)));
    };

    QRect want = start;
    // Mover y estirar no cambian el tamaño ni la mascara de la ventana (el lienzo): en Windows, estirar la ventana
    // translucida y cambiarle la mascara en cada paso hacia titilar los bordes que se movian.
    const QRect canvasBefore = frame.geometry();
    const QRegion maskBefore = frame.mask();
    drag(barPoint(), QPoint(50, 30));
    want.translate(50, 30);
    expectRegion(want, "mover desde la barrita");
    drag(right(), QPoint(40, 0));
    drag(right(), QPoint(-40, 0));
    expectRegion(want, "estirar y volver desde el borde derecho");
    check(frame.geometry() == canvasBefore, QStringLiteral("mover y estirar no cambian el lienzo: %1 (antes %2)").arg(rectText(frame.geometry()), rectText(canvasBefore)));
#ifndef Q_OS_MACOS
    check(frame.mask().isEmpty() && maskBefore.isEmpty(), QStringLiteral("Windows: el lienzo no lleva mascara (el alfa 0 deja pasar el mouse)"));
#else
    Q_UNUSED(maskBefore);
#endif
    check(bar->geometry().top() == frame.frameRect().top(), QStringLiteral("la barrita se movio con el marco"));
    drag(right(), QPoint(100, 0));
    want.setRight(want.right() + 100);
    expectRegion(want, "estirar desde el borde derecho");
    drag(bottom(), QPoint(0, 60));
    want.setBottom(want.bottom() + 60);
    expectRegion(want, "estirar desde el borde de abajo");
    drag(topLeft(), QPoint(-40, -20));
    want.setLeft(want.left() - 40);
    want.setTop(want.top() - 20);
    expectRegion(want, "estirar desde la esquina de arriba a la izquierda");
    drag(left(), QPoint(5000, 0));
    want.setLeft(want.right() + 1 - MeetFrameOverlay::minimumRegion().width());
    expectRegion(want, "achicar de mas desde la izquierda: queda el minimo y el borde derecho no se mueve");
    drag(bottom(), QPoint(0, -5000));
    want.setBottom(want.top() + MeetFrameOverlay::minimumRegion().height() - 1);
    expectRegion(want, "achicar de mas desde abajo: queda el minimo y el borde de arriba no se mueve");
    // Apretar adentro de la region no arrastra nada.
    drag(frame.frameRect().marginsRemoved(m).center(), QPoint(80, 80));
    expectRegion(want, "un click adentro de la region no mueve el marco");
    // Durante el arrastre de la barrita, la mano cerrada; al soltar, vuelve el cursor de donde quedo el mouse.
    drag(barPoint(), QPoint(0, 0));
    check(frame.cursorShape() == Qt::SizeAllCursor, QStringLiteral("al soltar en la barrita, el cursor de mover (no la mano cerrada)"));
#ifndef Q_OS_MACOS
    // Windows: el marco no se puede sacar del area libre de la pantalla (lo que sale del lienzo no se dibuja ni se
    // agarra): ni moviendolo ni estirandolo de mas.
    const QRect freeArea = frame.screen()->availableGeometry();
    const auto outerGlobal = [&]() { return frame.frameRect().translated(frame.geometry().topLeft()); };
    drag(barPoint(), QPoint(5000, 5000));
    check(freeArea.contains(outerGlobal()), QStringLiteral("Windows: mover de mas deja el marco adentro de la pantalla: %1 (%2)").arg(rectText(outerGlobal()), rectText(freeArea)));
    drag(barPoint(), QPoint(-5000, -5000));
    check(freeArea.contains(outerGlobal()) && outerGlobal().topLeft() == freeArea.topLeft(),
          QStringLiteral("Windows: y hacia el otro lado, la barrita queda arriba a la izquierda: %1").arg(rectText(outerGlobal())));
    const QRect leftBefore = frame.region();
    drag(right(), QPoint(5000, 0));
    check(freeArea.contains(outerGlobal()) && outerGlobal().right() == freeArea.right() && frame.region().left() == leftBefore.left(),
          QStringLiteral("Windows: estirar de mas frena en el borde y la izquierda queda quieta: %1").arg(rectText(outerGlobal())));
#endif

    // Proporcion fija (16:9, la de fabrica): estirar desde cualquier lado mantiene la forma de la region.
    frame.setAspectRatio(QSize(16, 9));
    const auto isWide = [](const QRect &r) { return qAbs(r.width() * 9 - r.height() * 16) <= 16; };
    frame.setRegion(QRect(120, 120, 384, 216));
    settle(frame);
    QRect before = frame.region();
    drag(right(), QPoint(96, 0));
    QRect got = frame.region();
    check(got.width() == 480 && isWide(got) && got.left() == before.left() && qAbs(got.center().y() - before.center().y()) <= 1,
          QStringLiteral("16:9 desde el borde derecho: %1 (ancho 480, izquierda quieta, mismo centro vertical)").arg(rectText(got)));
    before = got;
    drag(bottom(), QPoint(0, 45));
    got = frame.region();
    check(isWide(got) && got.top() == before.top() && got.height() == before.height() + 45 && qAbs(got.center().x() - before.center().x()) <= 1,
          QStringLiteral("16:9 desde el borde de abajo: %1 (arriba quieta, mismo centro horizontal)").arg(rectText(got)));
    before = got;
    drag(bottomRight(), QPoint(5, 45));
    got = frame.region();
    check(isWide(got) && got.topLeft() == before.topLeft() && got.height() == before.height() + 45,
          QStringLiteral("16:9 desde una esquina manda el lado que mas cambio: %1").arg(rectText(got)));
    // Nunca mas grande que la pantalla, y el eje centrado se corre para adentro.
    drag(right(), QPoint(5000, 0));
    got = frame.region();
    const QRect usable = frame.screen()->availableGeometry().marginsRemoved(m);
    check(isWide(got) && usable.contains(got), QStringLiteral("16:9 estirado de mas: entra en la pantalla %1 (%2)").arg(rectText(got), rectText(usable)));
    frame.setRegion(QRect(120, 120, 384, 216));
    settle(frame);
    before = frame.region();
    drag(left(), QPoint(5000, 0));
    got = frame.region();
    check(isWide(got) && got.width() == MeetFrameOverlay::minimumRegion().width() && got.right() == before.right(),
          QStringLiteral("16:9 al achicar de mas: el minimo, con la forma, y la derecha quieta: %1").arg(rectText(got)));
    // La forma elegida queda marcada en el menu Size y, si es fija, junto al tamaño en la barrita.
    const auto checkedShape = [&]() {
        for (QAction *action : frame.sizeMenu()->actions()) {
            if (action->isCheckable() && action->isChecked()) return action->data().toString();
        }
        return QString();
    };
    const auto sizeText = [&]() {
        for (QLabel *label : bar->findChildren<QLabel *>()) {
            if (label->text().contains(QChar(0x00D7))) return label->text();
        }
        return QString();
    };
    frame.setAspectChoice(QStringLiteral("4:3"), QSize(4, 3));
    check(checkedShape() == QLatin1String("4:3") && sizeText().endsWith(QStringLiteral("· 4:3")),
          QStringLiteral("forma 4:3: marcada en el menu (%1) y en la barrita (%2)").arg(checkedShape(), sizeText()));
    frame.setAspectChoice(QStringLiteral("free"), QSize());
    check(checkedShape() == QLatin1String("free") && !sizeText().contains(QLatin1Char(':')),
          QStringLiteral("forma libre: marcada en el menu (%1), sin forma en la barrita (%2)").arg(checkedShape(), sizeText()));
    before = frame.region();
    drag(bottom(), QPoint(0, 33));
    got = frame.region();
    check(got.height() == before.height() + 33 && got.width() == before.width(), QStringLiteral("libre: estirar abajo no toca el ancho: %1").arg(rectText(got)));

    fprintf(stdout, "meetframe-drag: %d/%d comprobaciones, %d fallas\n%s\n", checks - failures, checks, failures,
            failures ? "meetframe-drag FALLO" : "meetframe-drag ok");
    return failures ? 1 : 0;
}

// --ui-probe window-keys: Escape cierra la ventana (a la bandeja o a la barra de menu) y Ctrl+Alt+← → (⌘⌥ en mac)
// pasan de una pagina a la otra. Las teclas entran por la ruta del sistema (QWindowSystemInterface), con el mapa de
// atajos de Qt, como las del teclado real.
int runWindowKeysProbe()
{
    int failures = 0;
    int checks = 0;
    const auto check = [&](bool ok, const QString &what) {
        ++checks;
        failures += ok ? 0 : 1;
        fprintf(stdout, "  %s %s\n", ok ? "ok  " : "FAIL", qPrintable(what));
    };
    MemorySettingsStore store;
    MemorySettingsStore appStore;
    HostOptions options;
    options.captureMode = true;
    ModuleHost host(ModuleRegistry::all(), &store, options);
    MainWindow window(&host, MainWindow::Mode::Normal, &appStore);
    window.setAttribute(Qt::WA_DontShowOnScreen, true);
    const auto open = [&window]() {
        window.show();
        settle(window);
        window.activateWindow();
        if (window.windowHandle()) {
            QWindowSystemInterface::handleWindowActivated(window.windowHandle(), Qt::ActiveWindowFocusReason);
            QWindowSystemInterface::flushWindowSystemEvents();
        }
        QCoreApplication::processEvents();
    };
    open();
    QWindow *native = window.windowHandle();
    const QList<ModuleDescriptor> tools = host.descriptors();
    if (!native || tools.size() < 2) {
        fprintf(stderr, "window-keys: no hay ventana o faltan herramientas\n");
        return 1;
    }
    check(QApplication::activeWindow() == &window, QStringLiteral("la ventana queda activa"));
    // Una tecla como la manda el sistema: en mac el plugin de Cocoa prueba los atajos antes de mandar la tecla
    // (QGuiApplication no lo hace ahi); en Windows lo hace processKeyEvent. Se hace igual en los dos.
    const auto key = [native](int k, Qt::KeyboardModifiers mods) {
        if (!QWindowSystemInterface::handleShortcutEvent(native, 0, k, mods, 0, 0, 0)) {
            QWindowSystemInterface::handleKeyEvent<QWindowSystemInterface::SynchronousDelivery>(native, QEvent::KeyPress,
                                                                                              k, mods);
        }
        QWindowSystemInterface::handleKeyEvent<QWindowSystemInterface::SynchronousDelivery>(native, QEvent::KeyRelease,
                                                                                          k, mods);
        QCoreApplication::processEvents();
    };
    const Qt::KeyboardModifiers ctrlAlt = Qt::ControlModifier | Qt::AltModifier;

    check(window.currentPage() == MainWindow::kGeneral, QStringLiteral("arranca en General"));
    key(Qt::Key_Right, ctrlAlt);
    check(window.currentPage() == tools.first().id,
          QStringLiteral("Ctrl+Alt+Right: General -> %1 (%2)").arg(tools.first().id, window.currentPage()));
    key(Qt::Key_Right, ctrlAlt);
    check(window.currentPage() == tools.at(1).id,
          QStringLiteral("Ctrl+Alt+Right: -> %1 (%2)").arg(tools.at(1).id, window.currentPage()));
    key(Qt::Key_Left, ctrlAlt);
    key(Qt::Key_Left, ctrlAlt);
    check(window.currentPage() == MainWindow::kGeneral,
          QStringLiteral("Ctrl+Alt+Left dos veces vuelve a General (%1)").arg(window.currentPage()));
    key(Qt::Key_Left, ctrlAlt);
    check(window.currentPage() == tools.last().id,
          QStringLiteral("Ctrl+Alt+Left desde General da la vuelta a la ultima (%1)").arg(window.currentPage()));
    key(Qt::Key_Right, ctrlAlt);
    check(window.currentPage() == MainWindow::kGeneral,
          QStringLiteral("Ctrl+Alt+Right desde la ultima vuelve a General (%1)").arg(window.currentPage()));
    key(Qt::Key_Right, Qt::AltModifier);
    key(Qt::Key_Right, Qt::ControlModifier);
    key(Qt::Key_Right, Qt::NoModifier);
    check(window.currentPage() == MainWindow::kGeneral, QStringLiteral("Alt, Ctrl o la flecha sola no cambian de pagina"));

    // Un atajo grabandose (grabKeyboard): la combinacion es suya, no cambia de pagina, y Escape lo cancela sin cerrar.
    auto *row = new ShortcutRow(QStringLiteral("Probe"), QStringLiteral("Probe description."), window.centralWidget());
    row->show();
    Shortcut recorded;
    QObject::connect(row, &ShortcutRow::shortcutRecorded, [&recorded](const Shortcut &s) { recorded = s; });
    row->startRecording();
    key(Qt::Key_Right, ctrlAlt);
    check(window.currentPage() == MainWindow::kGeneral && !row->isRecording()
              && recorded == Shortcut{ctrlAlt, Qt::Key_Right},
          QStringLiteral("grabando, Ctrl+Alt+Right queda como atajo y no cambia de pagina (%1, %2)")
              .arg(window.currentPage(), recorded.toPortableString()));
    row->startRecording();
    key(Qt::Key_Escape, Qt::NoModifier);
    check(!row->isRecording() && window.isVisible(), QStringLiteral("grabando, Escape cancela la grabacion y no cierra"));
    delete row;

    // Un campo con foco: el primer Escape lo suelta, el segundo cierra.
    auto *field = new QLineEdit(window.centralWidget());
    field->show();
    field->setFocus(Qt::OtherFocusReason);
    QCoreApplication::processEvents();
    check(QApplication::focusWidget() == field, QStringLiteral("el campo de prueba tiene el foco"));
    key(Qt::Key_Escape, Qt::NoModifier);
    check(window.isVisible() && !field->hasFocus(), QStringLiteral("Escape en un campo solo le saca el foco"));
    key(Qt::Key_Escape, Qt::NoModifier);
    check(!window.isVisible(), QStringLiteral("el segundo Escape cierra la ventana"));
    delete field;

    open();
    check(window.isVisible(), QStringLiteral("la ventana vuelve a abrirse"));
    key(Qt::Key_Escape, Qt::ShiftModifier);
    check(window.isVisible(), QStringLiteral("Shift+Escape no cierra"));
    QWindowSystemInterface::handleKeyEvent<QWindowSystemInterface::SynchronousDelivery>(
        native, QEvent::KeyPress, Qt::Key_Escape, Qt::NoModifier, QString(), true);
    QCoreApplication::processEvents();
    check(window.isVisible(), QStringLiteral("la repeticion de un Escape mantenido no cierra"));
    key(Qt::Key_Escape, Qt::NoModifier);
    check(!window.isVisible(), QStringLiteral("Escape sin foco en un campo cierra la ventana"));

    fprintf(stdout, "window-keys: %d/%d comprobaciones, %d fallas\n%s\n", checks - failures, checks, failures,
            failures ? "window-keys FALLO" : "window-keys ok");
    return failures ? 1 : 0;
}

// Espera a que la ventana tome una paleta: el cambio se junta 30 ms (MainWindow::schedulePaletteRebuild).
void waitPalette(QWidget &root)
{
    QElapsedTimer timer;
    timer.start();
    while (timer.elapsed() < 150) {
        QCoreApplication::sendPostedEvents();
        QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
    }
    settle(root);
}

QPushButton *paletteButton(MainWindow &w)
{
    for (QPushButton *button : w.findChildren<QPushButton *>()) {
        if (button->property("lgaControl").toString() == QLatin1String("palette")) {
            return button;
        }
    }
    return nullptr;
}

void sendKey(QWidget *target, int key)
{
    if (!target) {
        return;
    }
    QKeyEvent press(QEvent::KeyPress, key, Qt::NoModifier);
    QKeyEvent release(QEvent::KeyRelease, key, Qt::NoModifier);
    QApplication::sendEvent(target, &press);
    QApplication::sendEvent(target, &release);
}

// --ui-probe palette-live [<carpeta>]: las seis paletas de Colors en vivo, en varias paginas (y una captura de
// cada una en la carpeta, si se pasa); el menu de Colors con las flechas (muestran en vivo), Escape (vuelve a la
// de antes) y Enter (la elige, la pide guardar y la ventana se rearma); la rueda no la cambia; los nombres
// entran enteros en el desplegable, que mide lo mismo que el de idioma. Con --lang es, en castellano.
int runPaletteProbe(const QStringList &args)
{
    int failures = 0;
    int checks = 0;
    const auto check = [&failures, &checks](bool ok, const QString &what) {
        ++checks;
        fprintf(stdout, "%s %s\n", ok ? "ok  " : "FAIL", qPrintable(what));
        if (!ok) {
            ++failures;
        }
    };
    const QString outDir = args.value(args.indexOf(QStringLiteral("palette-live")) + 1);
    const bool shots = !outDir.startsWith(QLatin1String("--")) && !outDir.isEmpty() && QFileInfo(outDir).isDir();
    MemorySettingsStore store;
    HostOptions options;
    options.captureMode = true;
    ModuleHost host(ModuleRegistry::all(), &store, options);
    // Las herramientas como en el canvas (la ventana «window»).
    if (!canvasFixture(host, QString())) {
        return 1;
    }
    MainWindow w(&host, MainWindow::Mode::Capture, nullptr);
    w.setAttribute(Qt::WA_DontShowOnScreen, true);
    int rebuilt = 0;
    QStringList requested;
    const auto wire = [&w, &requested]() {
        if (GeneralPage *general = w.generalPage()) {
            // Como AppController: guarda (aca, anota) y pide el rearmado.
            QObject::connect(general, &GeneralPage::paletteChangeRequested, &w, [&w, &requested](const QString &id) {
                requested << id;
                if (id != Palette::currentPreset()) {
                    Palette::applyPreset(id);
                }
                w.schedulePaletteRebuild();
            });
        }
    };
    QObject::connect(&w, &MainWindow::rebuilt, [&rebuilt, &wire]() {
        ++rebuilt;
        wire();
    });
    wire();
    w.show();
    settle(w);

    // 1. Cada paleta en vivo, en varias paginas.
    const QStringList views = {QStringLiteral("general"), QStringLiteral("diskSpace"), QStringLiteral("nukeShortcuts"),
                               QStringLiteral("openInNukeX"), QStringLiteral("windowLayouts")};
    for (const QString &id : Palette::presetIds()) {
        const int before = rebuilt;
        check(Palette::applyPreset(id), QStringLiteral("%1: se carga").arg(id));
        waitPalette(w);
        check(rebuilt == before + 1, QStringLiteral("%1: la ventana se rearmo una vez (%2)").arg(id).arg(rebuilt - before));
        const QString sheet = qApp->styleSheet();
        const QString desk = Theme::hex(Theme::kDesk);
        check(sheet.contains(QStringLiteral("QWidget#central { background-color: %1; }").arg(desk)),
              QStringLiteral("%1: la mesa de la hoja global es %2").arg(id, desk));
        check(sheet.contains(QStringLiteral("QLabel#sideLabel { color: %1;").arg(Palette::base(QStringLiteral("section")).name().toUpper())),
              QStringLiteral("%1: rotulos del indice en el color de su grupo").arg(id));
        check(qApp->palette().color(QPalette::Window) == Theme::color(Theme::kWindow),
              QStringLiteral("%1: la paleta de Qt sigue a la hoja").arg(id));
        for (const QString &view : views) {
            w.selectPage(view);
            settle(w);
            const QPixmap pm = w.grab();
            check(!pm.isNull() && w.currentPage() == view, QStringLiteral("%1: %2 se pinta").arg(id, view));
            if (shots) {
                pm.save(QDir(outDir).filePath(QStringLiteral("%1_%2.png").arg(id, view)));
            }
        }
    }

    // 2. El desplegable de Colors.
    Palette::applyPreset(Palette::defaultPreset());
    waitPalette(w);
    w.selectPage(QStringLiteral("general"));
    settle(w);
    QPushButton *button = paletteButton(w);
    check(button != nullptr, QStringLiteral("hay desplegable de Colors"));
    if (!button) {
        fprintf(stdout, "palette-live: %d/%d comprobaciones, %d fallas\npalette-live FALLO\n", checks - failures, checks, failures);
        return 1;
    }
    check(button->text() == Palette::presetName(Palette::defaultPreset()),
          QStringLiteral("muestra la de fabrica (%1)").arg(button->text()));
    QPushButton *language = nullptr;
    for (QPushButton *b : w.findChildren<QPushButton *>()) {
        if (b != button && b->objectName() == QLatin1String("fieldButton") && b->parentWidget() == button->parentWidget()) {
            language = b;
        }
    }
    check(language && language->width() == button->width(),
          QStringLiteral("mide lo mismo que el de idioma (%1 y %2)").arg(button->width()).arg(language ? language->width() : -1));
    const QString keep = button->text();
    for (const QString &id : Palette::presetIds()) {
        button->setText(Palette::presetName(id));
        check(button->sizeHint().width() <= button->width(),
              QStringLiteral("«%1» entra entero (%2 de %3)").arg(Palette::presetName(id)).arg(button->sizeHint().width()).arg(button->width()));
    }
    button->setText(keep);
    if (shots) {
        w.grab().save(QDir(outDir).filePath(QStringLiteral("menu_general.png")));
    }

    // Flechas abajo, abajo y Escape: muestran la segunda y la tercera, y vuelve a la de antes.
    const QStringList ids = Palette::presetIds();
    QStringList seen;
    const QString menuShot = shots ? QDir(outDir).filePath(QStringLiteral("menu_abierto.png")) : QString();
    QTimer::singleShot(60, [&seen, &menuShot]() {
        // El menu recien abierto, con la paleta de fabrica (antes de las flechas, que previsualizan otra).
        if (QWidget *popup = QApplication::activePopupWidget(); popup && !menuShot.isEmpty()) {
            popup->grab().save(QFileInfo(menuShot).dir().filePath(QStringLiteral("menu_inicial.png")));
            // Y con una fila resaltada (la tercera), como cuando el mouse pasa por encima.
            if (auto *menu = qobject_cast<QMenu *>(popup); menu && menu->actions().size() > 2) {
                QAction *before = menu->activeAction();
                menu->setActiveAction(menu->actions().at(2));
                popup->grab().save(QFileInfo(menuShot).dir().filePath(QStringLiteral("menu_inicial_resaltada.png")));
                menu->setActiveAction(before); // las flechas de abajo parten de donde estaban
            }
        }
        sendKey(QApplication::activePopupWidget(), Qt::Key_Down);
        QTimer::singleShot(80, [&seen, &menuShot]() {
            seen << Palette::currentPreset();
            sendKey(QApplication::activePopupWidget(), Qt::Key_Down);
            QTimer::singleShot(80, [&seen, &menuShot]() {
                seen << Palette::currentPreset();
                if (QWidget *popup = QApplication::activePopupWidget(); popup && !menuShot.isEmpty()) {
                    popup->grab().save(menuShot);
                }
                sendKey(QApplication::activePopupWidget(), Qt::Key_Escape);
            });
        });
    });
    const int requestsBefore = requested.size();
    button->click();
    waitPalette(w);
    check(seen.value(0) == ids.value(1), QStringLiteral("flecha abajo: %1 en vivo (%2)").arg(ids.value(1), seen.value(0)));
    check(seen.value(1) == ids.value(2), QStringLiteral("otra flecha: %1 en vivo (%2)").arg(ids.value(2), seen.value(1)));
    check(Palette::currentPreset() == ids.value(0), QStringLiteral("Escape vuelve a %1 (%2)").arg(ids.value(0), Palette::currentPreset()));
    check(requested.size() == requestsBefore + 1 && requested.last() == ids.value(0),
          QStringLiteral("Escape pide rearmar con la de antes"));

    // Flecha abajo y Enter: la elige.
    button = paletteButton(w);
    check(button != nullptr, QStringLiteral("hay desplegable despues de rearmar"));
    if (button) {
        QTimer::singleShot(60, []() {
            sendKey(QApplication::activePopupWidget(), Qt::Key_Down);
            QTimer::singleShot(80, []() { sendKey(QApplication::activePopupWidget(), Qt::Key_Return); });
        });
        const int rebuiltBefore = rebuilt;
        button->click();
        waitPalette(w);
        check(Palette::currentPreset() == ids.value(1), QStringLiteral("Enter elige %1 (%2)").arg(ids.value(1), Palette::currentPreset()));
        check(!requested.isEmpty() && requested.last() == ids.value(1), QStringLiteral("Enter pide guardar %1").arg(ids.value(1)));
        check(rebuilt > rebuiltBefore, QStringLiteral("la ventana se rearmo con la elegida"));
        button = paletteButton(w);
        check(button && button->text() == Palette::presetName(ids.value(1)),
              QStringLiteral("el desplegable nuevo dice %1").arg(Palette::presetName(ids.value(1))));
    }

    // La rueda no la cambia.
    if (button) {
        const QString current = Palette::currentPreset();
        const QPointF at(button->width() / 2.0, button->height() / 2.0);
        for (const int delta : {-120, 120}) {
            QWheelEvent wheel(at, button->mapToGlobal(at), QPoint(), QPoint(0, delta), Qt::NoButton, Qt::NoModifier,
                              Qt::NoScrollPhase, false);
            QApplication::sendEvent(button, &wheel);
        }
        waitPalette(w);
        check(Palette::currentPreset() == current && !QApplication::activePopupWidget(), QStringLiteral("la rueda no cambia la paleta"));
    }

    // Con los colores del codigo la hoja vuelve a ser la escrita (Theme.h), sin traducir nada.
    Palette::apply(Palette::factory());
    waitPalette(w);
    check(Palette::isFactory() && qApp->styleSheet().contains(QStringLiteral("QWidget#central { background-color: #0D0D0F; }")),
          QStringLiteral("con los colores del codigo la mesa vuelve a #0D0D0F"));
    fprintf(stdout, "palette-live: %d/%d comprobaciones, %d fallas\n%s\n", checks - failures, checks, failures,
            failures ? "palette-live FALLO" : "palette-live ok");
    return failures ? 1 : 0;
}

// --ui-probe palette-editor <carpeta>: el editor de desarrollo y su aviso de ejemplo, con la paleta de fabrica y
// con Magenta, capturados en la carpeta. Lee y escribe solo adentro de <carpeta>/paletas.
int runPaletteEditorProbe(const QStringList &args)
{
    const QString outDir = args.value(args.indexOf(QStringLiteral("palette-editor")) + 1);
    if (outDir.isEmpty() || !QFileInfo(outDir).isDir()) {
        fprintf(stderr, "uso: --ui-probe palette-editor <carpeta existente>\n");
        return 2;
    }
    int failures = 0;
    const QString folder = QDir(outDir).filePath(QStringLiteral("paletas"));
    PaletteEditor editor(folder);
    editor.setAttribute(Qt::WA_DontShowOnScreen, true);
    editor.show();
    settle(editor);
    for (const QString &id : {Palette::defaultPreset(), QStringLiteral("default-2")}) {
        Palette::applyPreset(id);
        Theme::refresh(*qApp);
        settle(editor);
        if (!editor.grab().save(QDir(outDir).filePath(QStringLiteral("editor_%1.png").arg(id)))) {
            ++failures;
        }
        editor.showSampleNotice();
        QWidget *notice = editor.sampleNotice();
        if (notice) {
            settle(*notice);
        }
        if (!notice || !notice->grab().save(QDir(outDir).filePath(QStringLiteral("aviso_%1.png").arg(id)))) {
            ++failures;
        }
    }
    const bool folderMade = QFileInfo(folder).isDir();
    fprintf(stdout, "palette-editor: capturas %s, carpeta %s\n%s\n", failures ? "con fallas" : "ok", folderMade ? "ok" : "falta",
            failures || !folderMade ? "palette-editor FALLO" : "palette-editor ok");
    return failures || !folderMade ? 1 : 0;
}

int runUiProbe(const QStringList &args)
{
    if (QGuiApplication::platformName() != QLatin1String("offscreen")) {
        fprintf(stderr, "ui-probe: requires QT_QPA_PLATFORM=offscreen (platform is '%s')\n",
                qPrintable(QGuiApplication::platformName()));
        return 2;
    }
    const QString probe = args.value(args.indexOf(QStringLiteral("--ui-probe")) + 1);
    if (probe == QLatin1String("window-layouts-editor-scroll")) {
        return runWindowLayoutsEditorScrollProbe();
    }
    if (probe == QLatin1String("switch-anim")) {
        return runSwitchAnimProbe();
    }
    if (probe == QLatin1String("hold-keys")) {
        return runHoldKeysProbe();
    }
    if (probe == QLatin1String("recorder-guard")) {
        return runRecorderGuardProbe();
    }
    if (probe == QLatin1String("page-fit")) {
        return runPageFitProbe();
    }
#ifdef Q_OS_WIN
    if (probe == QLatin1String("window-placement")) {
        return runWindowPlacementProbe();
    }
#endif
    if (probe == QLatin1String("window-release")) {
        return runWindowReleaseProbe();
    }
    if (probe == QLatin1String("disk-reminder")) {
        return runDiskReminderProbe();
    }
    if (probe == QLatin1String("threshold-drag")) {
        return runThresholdDragProbe();
    }
    if (probe == QLatin1String("tooltip-hover")) {
        return runTooltipProbe();
    }
    if (probe == QLatin1String("rebuild-lang")) {
        return runRebuildProbe();
    }
    if (probe == QLatin1String("match-words-typing")) {
        return runMatchWordsProbe();
    }
    if (probe == QLatin1String("tray-icon")) {
        return runTrayIconProbe();
    }
    if (probe == QLatin1String("cleanup-freeze")) {
        return runCleanupFreezeProbe(args);
    }
    if (probe == QLatin1String("cleanup-sort")) {
        return runCleanupSortProbe();
    }
    if (probe == QLatin1String("nav-fit")) {
        return runNavFitProbe();
    }
    if (probe == QLatin1String("how-it-works")) {
        return runHowItWorksProbe();
    }
    if (probe == QLatin1String("titlebar-drag")) {
        return runTitleBarDragProbe();
    }
    if (probe == QLatin1String("palette-live")) {
        return runPaletteProbe(args);
    }
    if (probe == QLatin1String("palette-editor")) {
        return runPaletteEditorProbe(args);
    }
    if (probe == QLatin1String("window-keys")) {
        return runWindowKeysProbe();
    }
    if (probe == QLatin1String("meetframe-drag")) {
        return runMeetFrameDragProbe();
    }
    if (probe == QLatin1String("net-retry")) {
        return runNetRetryProbe(args);
    }
    if (probe != QLatin1String("threshold-focus")) {
        fprintf(stderr, "ui-probe: unknown case '%s' (threshold-focus)\n", qPrintable(probe));
        return 2;
    }

    int failures = 0;
    const auto check = [&failures](bool ok, const char *what) {
        fprintf(stdout, "%s %s\n", ok ? "ok  " : "FAIL", what);
        if (!ok) {
            ++failures;
        }
    };
    const auto settle = []() {
        for (int i = 0; i < 5; ++i) {
            QCoreApplication::sendPostedEvents();
            QCoreApplication::processEvents();
        }
    };

    // DiskState sin persistencia y un disco de prueba: no se lee ni se escribe nada real.
    DiskState state(nullptr);
    state.addDiskWatch(QStringLiteral("C:/"), QStringLiteral("Windows"));
    state.setDriveReadings({probeDrive()}, QStringList(), true, QDateTime::currentDateTime());

    // La tarjeta interactiva real (con sus connects y su filtro de clicks), sola en una ventana de la
    // plataforma offscreen: show() ahi no llega a ninguna pantalla.
    QWidget host;
    auto *layout = new QVBoxLayout(&host);
    auto *card = new DiskCard(&state, true, &host);
    layout->addWidget(card);
    QObject::connect(&state, &DiskState::changed, card, &DiskCard::refresh);
    host.resize(440, 260);
    host.show();
    host.activateWindow();
    settle();

    auto *spin = card->findChild<QSpinBox *>(QStringLiteral("threshold"));
    auto *edit = spin ? spin->findChild<QLineEdit *>() : nullptr;
    check(spin && edit, "la fila del disco tiene su campo de umbral");
    if (!spin || !edit) {
        return 1;
    }
    const auto editing = [spin]() {
        QWidget *focused = QApplication::focusWidget();
        return focused && (focused == spin || spin->isAncestorOf(focused));
    };
    const auto type = [&](const QString &text) {
        spin->setFocus(Qt::MouseFocusReason);
        settle();
        edit->selectAll();
        edit->insert(text);
    };
    const auto press = [&](int key) {
        QWidget *target = QApplication::focusWidget() ? QApplication::focusWidget() : spin;
        QKeyEvent down(QEvent::KeyPress, key, Qt::NoModifier);
        QCoreApplication::sendEvent(target, &down);
        QKeyEvent up(QEvent::KeyRelease, key, Qt::NoModifier);
        if (QApplication::focusWidget()) {
            QCoreApplication::sendEvent(QApplication::focusWidget(), &up);
        }
        settle();
    };
    const auto threshold = [&state]() { return state.diskWatches().value(0).value; };

    // Al abrir la ventana nada tiene el teclado: Qt le da el foco solo al primer control que acepta
    // Tab, y el campo del umbral no tiene que ser ese.
    check(QApplication::activeWindow() == &host, "la ventana de prueba esta activa");
    check(!editing(), "al abrir la ventana, el campo no tiene el teclado");

    // Otra ventana al frente y de vuelta: al reactivarse tampoco lo toma.
    QWidget other;
    other.resize(100, 100);
    other.show();
    other.activateWindow();
    settle();
    host.activateWindow();
    settle();
    check(QApplication::activeWindow() == &host, "la ventana de prueba vuelve a estar activa");
    check(!editing(), "al volver a la ventana, el campo no tiene el teclado");
    other.hide();
    host.activateWindow();
    settle();

    // Un click REAL en el campo tiene que seguir activandolo. Qt da foco por click solo a los eventos
    // que llegan del sistema de ventanas (un sendEvent no cuenta), asi que aca se verifica lo que Qt
    // mira en ese momento: que el campo y su spin box (el campo le pasa el foco a el) acepten foco
    // por click. El click con el mouse lo prueba Lega.
    check((edit->focusPolicy() & Qt::ClickFocus) == Qt::ClickFocus
              && (spin->focusPolicy() & Qt::ClickFocus) == Qt::ClickFocus,
          "el campo acepta foco por click");
    check((spin->focusPolicy() & Qt::TabFocus) == 0, "el campo no acepta foco por Tab");

    // Precondicion: sin esto los chequeos de "solto el teclado" no prueban nada.
    type(QStringLiteral("75"));
    check(editing(), "al escribir, el campo tiene el teclado");

    press(Qt::Key_Return);
    check(threshold() == 75, "Enter guarda el valor escrito (75)");
    check(!editing(), "Enter suelta el campo");

    type(QStringLiteral("20"));
    press(Qt::Key_Escape);
    check(threshold() == 75, "Escape no guarda lo escrito (sigue en 75)");
    check(spin->value() == 75, "Escape vuelve el campo al valor guardado");
    check(!editing(), "Escape suelta el campo");

    type(QStringLiteral("30"));
    QPushButton *add = card->addButton();
    const QPointF inside(add->width() / 2.0, add->height() / 2.0);
    QMouseEvent click(QEvent::MouseButtonPress, inside, add->mapToGlobal(inside), Qt::LeftButton, Qt::LeftButton,
                      Qt::NoModifier);
    QCoreApplication::sendEvent(add, &click);
    settle();
    check(threshold() == 30, "un click afuera guarda el valor escrito (30)");
    check(!editing(), "un click afuera suelta el campo");

    type(QStringLiteral("40"));
    QMouseEvent clickInside(QEvent::MouseButtonPress, QPointF(5, 5), edit->mapToGlobal(QPointF(5, 5)), Qt::LeftButton,
                            Qt::LeftButton, Qt::NoModifier);
    QCoreApplication::sendEvent(edit, &clickInside);
    settle();
    check(editing(), "un click adentro del mismo campo lo deja escribiendo");

    fprintf(stdout, "%s: %d fallas\n", failures == 0 ? "ui-probe ok" : "ui-probe FALLO", failures);
    return failures == 0 ? 0 : 1;
}
