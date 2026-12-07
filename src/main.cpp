#include "app/AppController.h"
#include "dev/PaletteEditor.h"
#include "app/ExternalDispatch.h"
#include "app/ModuleRegistry.h"
#include "app/SettingsStore.h"
#include "app/SingleInstance.h"
#include "app/UninstallCleanup.h"
#include "core/AppPaths.h"
#include "core/AppSettings.h"
#include "core/AutomatedRun.h"
#include "core/BuildTree.h"
#include "core/I18n.h"
#include "core/DebugFlags.h"
#include "core/LgaHeadlessGuard.h"
#include "core/LgaRegistry.h"
#include "core/RunMode.h"
#include "core/UiScale.h"
#if defined(Q_OS_WIN) || defined(Q_OS_MACOS)
#include "modules/dictation/DictationWorker.h"
#endif
#ifdef Q_OS_WIN
#include "modules/diskspace/cleanup/InstallerCleanup.h"
#include "modules/openinnukex/win/OldClientMigration.h"
#include "platform/AdminWindowHelper.h"
#endif
#include "modules/diskspace/cleanup/ScanEngine.h"
#include "platform/AutoStart.h"
#include "platform/ComApartment.h"
#include "platform/ScreenInfo.h"
#include "platform/ToastActivation.h"
#include "platform/WindowActivation.h"
#include "qa/Measure.h"
#include "qa/SelfTest.h"
#include "qa/UiShot.h"
#include "ui/Theme.h"

#include <QApplication>
#include <QCoreApplication>
#include <QDateTime>
#include <QDebug>
#include <QDir>
#include <QFile>
#include <QFileOpenEvent>
#include <QIcon>
#include <QLockFile>
#include <QMutex>
#include <QMutexLocker>
#include <QSystemTrayIcon>
#include <QTextStream>
#include <QTimer>

#include <cstdio>
#include <functional>

namespace {

/**
 * Marcador de version embebido en el binario. Lo lee un guard del instalador (findstr sobre el exe)
 * para verificar QUE VERSION quedo compilada antes de empaquetar. Mismo mecanismo que
 * LGA_FolderSwitch y LGA_MediaTools_v2. Dos condiciones:
 *  - Literal NARROW (char[]): findstr busca bytes, y un literal UTF-16 no aparece.
 *  - REFERENCIADO: sin uso, el linker lo descarta. El qDebug() de main() lo referencia.
 */
const char kBuildVersionMarker[] = "LGA_MIGHTYTOOLS_BUILD_VERSION=" MIGHTYTOOLS_VERSION;

// Log a archivo: la app no tiene consola, sin esto qDebug es invisible. Se activa con log=true en
// config/debug_flags.txt. La ruta sale de AppPaths, que no depende del directorio de trabajo
// (lanzada por la Run key, el cwd es System32).
void fileMessageHandler(QtMsgType, const QMessageLogContext &, const QString &msg)
{
    static const bool enabled = DebugFlags::isOn(QStringLiteral("log"));
    if (!enabled) {
        return;
    }
    // En el heap y sin destruir, a proposito: Qt sigue mandando mensajes DESPUES de que main()
    // devuelve (la descarga de plugins, por ejemplo), cuando un `static QFile` de esta funcion ya
    // fue destruido. Escribir sobre el objeto destruido terminaba la app con una violacion de
    // acceso al salir (0xC0000005). El sistema cierra el archivo al terminar.
    static QFile *const logFile = new QFile(AppPaths::logFile());
    static const bool opened = logFile->open(QIODevice::WriteOnly | QIODevice::Append | QIODevice::Text);
    if (!opened) {
        return;
    }
    // Los mensajes llegan de varios hilos, y un QFile no se puede usar de a dos. Tampoco se destruye.
    static QMutex *const writing = new QMutex;
    const QMutexLocker locker(writing);
    QTextStream out(logFile);
    out << QDateTime::currentDateTime().toString(QStringLiteral("HH:mm:ss.zzz")) << ' ' << msg << '\n';
    out.flush();
}

// El area de la pantalla principal leida antes de la QApplication: despues Qt declara el DPI del proceso y
// la misma lectura vuelve en otra escala.
QSize g_startupScreenArea;

// Lo que hace falta leer del log cuando "no arranca con el sistema".
void logStartupDiagnostics()
{
    const QString stored = AutoStart::storedCommand();
    qInfo() << "Exe:" << QDir::toNativeSeparators(QCoreApplication::applicationFilePath())
            << "| arbol de build:" << AppPaths::isBuildTree() << "| raiz:" << AppPaths::rootDir()
            << "| inicio automatico disponible:" << AutoStart::availability().available;
    qInfo() << "Inicio con la sesion:" << (AutoStart::isEnabled() ? "activo" : "inactivo")
            << "| valor en Run:" << (stored.isEmpty() ? QStringLiteral("(ninguno)") : stored)
            << "| deshabilitado en Task Manager:" << AutoStart::disabledByTaskManager();
    qInfo() << "Tamano de interfaz:" << UiScale::sessionLevel() << "| guardado:" << UiScale::readSavedLevel()
            << "| pantalla principal sin escalar:" << g_startupScreenArea
            << "| factor:" << UiScale::factor(UiScale::sessionLevel())
            << "| DPR de la pantalla principal:" << qApp->devicePixelRatio()
            << "| settings:" << QDir::toNativeSeparators(AppSettings::filePath());
}

bool hasArg(int argc, char *argv[], const char *name)
{
    for (int i = 1; i < argc; ++i) {
        if (qstrcmp(argv[i], name) == 0) {
            return true;
        }
    }
    return false;
}

// El candado de la instancia unica (lo comparten la residente y --quit).
QString singletonLockPath()
{
    return QDir(QDir::tempPath()).filePath(QStringLiteral("com.lga.mightytools.singleton.lock"));
}

// El valor que sigue a un argumento ("--ui-scale 2"), o vacio.
QByteArray argValue(int argc, char *argv[], const char *name)
{
    for (int i = 1; i + 1 < argc; ++i) {
        if (qstrcmp(argv[i], name) == 0) {
            return QByteArray(argv[i + 1]);
        }
    }
    return QByteArray();
}

// --simulate-action <accion> [args] [--settings-file <ruta>]: la secuencia real de una herramienta
// con el inyector en solo loguear. "<id>:<accion>" elige la herramienta; sin prefijo, se prueba cada
// una (la que no conoce la accion devuelve 2). Los settings se leen EN MEMORIA (vacios): la prueba no
// ve el settings.ini del usuario. Con --settings-file se leen de ese archivo, elegido a proposito.
const char kSimulateUsage[] =
    "usage: --simulate-action <tool:action> [args] [--settings-file <settings.ini>]\n"
    "  settings are read in memory (empty) unless --settings-file is given\n";

int runSimulateAction(const QStringList &arguments)
{
    QStringList args = arguments;
    const int fileIndex = args.indexOf(QStringLiteral("--settings-file"));
    if (fileIndex >= 0) {
        if (fileIndex + 1 >= args.size()) {
            std::fprintf(stderr, "%s", kSimulateUsage);
            return 2;
        }
        AppSettings::useFile(args.at(fileIndex + 1));
        args.remove(fileIndex, 2);
    } else {
        AppSettings::useMemoryOnly();
    }
    const int index = args.indexOf(QStringLiteral("--simulate-action"));
    const QString which = args.value(index + 1);
    if (which.isEmpty()) {
        std::fprintf(stderr, "%s", kSimulateUsage);
        return 2;
    }
    const QStringList rest = args.mid(index + 2);
    const QString moduleId = which.contains(QLatin1Char(':')) ? which.section(QLatin1Char(':'), 0, 0) : QString();
    const QString action = which.contains(QLatin1Char(':')) ? which.section(QLatin1Char(':'), 1) : which;
    for (const ModuleDescriptor &d : ModuleRegistry::all()) {
        if (!d.simulateAction || (!moduleId.isEmpty() && d.id != moduleId)) {
            continue;
        }
        const int code = d.simulateAction(action, rest);
        if (code != 2) {
            return code;
        }
    }
    std::fprintf(stderr, "simulate-action: nadie conoce '%s'\n", qPrintable(which));
    return 2;
}

// Fuentes embebidas, icono y hoja de estilo: lo comparten la app, el modo corto y la captura de QA.
void applyAppStyle(QApplication &app)
{
    Theme::apply(app);
    app.setWindowIcon(QIcon(QStringLiteral(":/icons/LGA_MightyTools.png")));
}

void setNames()
{
    // Los dos nombres ANTES de cualquier QStandardPaths: AppDataLocation saltea los vacios.
    QCoreApplication::setOrganizationName(QStringLiteral("LGA"));
    QCoreApplication::setApplicationName(QStringLiteral("LGA_MightyTools"));
    QCoreApplication::setApplicationVersion(QStringLiteral(MIGHTYTOOLS_VERSION));
}

// mac: un .nk o un link que lanza la app cerrada llega como QFileOpenEvent apenas arranca el event loop,
// antes de que exista AppController (que espera la barra de menu). Sin esto se perderia: se guarda y
// AppController lo atiende al crearse.
class EarlyFileOpens : public QObject
{
public:
    QStringList pending;

    bool eventFilter(QObject *watched, QEvent *event) override
    {
        if (event->type() == QEvent::FileOpen) {
            auto *open = static_cast<QFileOpenEvent *>(event);
            pending << ExternalDispatch::fileOpenArgument(open->url());
            return true;
        }
        return QObject::eventFilter(watched, event);
    }
};

} // namespace

int main(int argc, char *argv[])
{
    // ANTES de cualquier QCoreApplication/QApplication: si se pidio una plataforma de Qt
    // (QT_QPA_PLATFORM=offscreen, como en toda corrida sin pantalla) y falta su plugin, Qt abre un
    // cartel modal desde adentro del constructor. El guard sale por stderr con un codigo; sin
    // plataforma pedida no decide nada.
    if (const int guard = LgaHeadlessGuard::check(argc, argv)) {
        return guard;
    }
    AppPaths::init(argc > 0 ? argv[0] : nullptr);
    // COM en modo apartment, una vez, antes de cualquier modulo (plan 4.4).
    const ComApartment com;

#ifdef Q_OS_WIN
    // --admin-window-helper (lo lanza Window Layouts, elevado): solo escucha atajos y mueve ventanas de
    // administrador mientras viva la app que lo lanzo. Sin bandeja, ventana, instancia unica, settings
    // ni registro LGA.
    if (hasArg(argc, argv, "--admin-window-helper")) {
        return AdminWindowHelper::runHelper(argc, argv);
    }
    // --installer-cleanup (lo lanza la limpieza de Disk Space, elevado, una vez por limpieza): vuelve a
    // verificar los instaladores huerfanos pedidos y los manda a la Papelera. Mismo modo corto.
    if (hasArg(argc, argv, "--installer-cleanup")) {
        return InstallerCleanup::runHelper(argc, argv);
    }
#endif
#if defined(Q_OS_WIN) || defined(Q_OS_MACOS)
    // --dictation-worker (lo lanza el motor de dictado, sin elevar): carga el motor y el modelo en este
    // proceso aparte y habla con la app por stdin/stdout. Mismo modo corto.
    if (hasArg(argc, argv, "--dictation-worker")) {
        return DictationWorker::run(argc, argv);
    }
#endif

    // --uninstall-cleanup (lo llama el desinstalador): ANTES de todo lo demas (modo corto, registro
    // LGA, instancia unica, ventanas). QCoreApplication, sin dialogos; el detalle va a stdout y, con
    // log=true, al debug.log. Sale 0 si borro todo lo propio, 1 si algo fallo.
    if (hasArg(argc, argv, "--uninstall-cleanup")) {
        QCoreApplication app(argc, argv);
        setNames();
        AppSettings::useMemoryOnly();
        if (DebugFlags::isOn(QStringLiteral("log"))) {
            qInstallMessageHandler(fileMessageHandler);
        }
        return UninstallCleanup::runFromCommandLine();
    }

    // --quit (lo usa instalador.bat antes de instalar): le pide a la copia residente, sea cual sea su exe,
    // que salga como desde «Quit» de la bandeja, y espera a que suelte la instancia unica. Modo corto:
    // sin ventanas, sin registro LGA, sin settings. Sale 0 si no queda ninguna copia corriendo y 1 si
    // la residente sigue ahi (una version vieja que no entiende el pedido: la cierra el instalador).
    if (hasArg(argc, argv, "--quit")) {
        QCoreApplication app(argc, argv);
        QLockFile lock(singletonLockPath());
        if (lock.tryLock(0)) {
            return 0; // no habia ninguna
        }
        SingleInstance::askResidentToQuit();
        const bool gone = lock.tryLock(5000);
        if (gone) {
            lock.unlock();
        }
        return gone ? 0 : 1;
    }

    // Mudanza del cliente viejo de Open in NukeX (plan seccion 9). Los llama el instalador: mismo modo
    // corto que --uninstall-cleanup (sin ventanas, sin instancia unica, sin registro LGA), pero con el
    // settings.ini de verdad. Solo Windows.
    const bool migrateOld = hasArg(argc, argv, "--migrate-openinnukex");
    const bool removeOld = hasArg(argc, argv, "--remove-old-client");
    if (migrateOld || removeOld) {
        QCoreApplication app(argc, argv);
        setNames();
        if (DebugFlags::isOn(QStringLiteral("log"))) {
            qInstallMessageHandler(fileMessageHandler);
        }
#ifdef Q_OS_WIN
        return removeOld ? OldClientMigration::runRemoveFromCommandLine(app.arguments())
                         : OldClientMigration::runMigrateFromCommandLine(app.arguments());
#else
        std::printf("--migrate-openinnukex / --remove-old-client: solo Windows\n");
        return 0;
#endif
    }

    // Arneses sin pantalla: QCoreApplication, sin plugin de plataforma, sin log a archivo.
    if (hasArg(argc, argv, "--self-test")) {
        // Antes que nada: lo que borra o abre algo del sistema queda inerte (core/AutomatedRun.h).
        AutomatedRun::enable();
        QCoreApplication app(argc, argv);
        setNames();
        AppSettings::useMemoryOnly();
        return SelfTest::run();
    }
    if (hasArg(argc, argv, "--simulate-action")) {
        AutomatedRun::enable();
        QCoreApplication app(argc, argv);
        setNames();
        return runSimulateAction(app.arguments());
    }

    // --ui-shot y la medicion no escriben en el debug.log: una corrida de QA no deja rastros fuera
    // de su salida.
    const bool uiShot = hasArg(argc, argv, "--ui-shot");
    const bool uiProbe = hasArg(argc, argv, "--ui-probe");
    const bool measureCycles = hasArg(argc, argv, "--measure-cycles");
    const bool measureIdle = hasArg(argc, argv, "--measure-idle");
    const bool measurePages = hasArg(argc, argv, "--measure-pages");
    const bool measureFonts = hasArg(argc, argv, "--measure-fonts");
    const bool notifyPreview = hasArg(argc, argv, "--notify-preview");
    const bool automated = uiShot || uiProbe || measureCycles || measureIdle || measurePages || measureFonts || notifyPreview;
    if (automated) {
        AutomatedRun::enable();
        // Desde aca LgaRunMode::canPersistConfig() contesta "no" para toda la corrida.
        LgaRunMode::setCaptureMode(true);
    } else {
        qInstallMessageHandler(fileMessageHandler);
    }
    qDebug() << kBuildVersionMarker;
    LgaBuildTree::warnIfInvalidOverride();

    // Tamano de la interfaz (core/UiScale.h): Qt lo lee al crear la QApplication. La app lo lee de su
    // settings.ini (los nombres van antes, para la ruta; sin nada guardado, el 1). Las capturas lo
    // eligen con --ui-scale <0..2> y sin el flag van en 0, el tamano del diseno aprobado.
    setNames();
    if (automated) {
        UiScale::applyBeforeApp(argValue(argc, argv, "--ui-scale").toInt());
        // --screen-area 1366x728: la pantalla chica del limite (D-35). Sin el flag, sin limite.
        const QList<QByteArray> area = argValue(argc, argv, "--screen-area").split('x');
        UiScale::overrideScreenArea(area.size() == 2 ? QSize(area.at(0).toInt(), area.at(1).toInt()) : QSize());
    } else {
        // Recortado a lo que entra en la pantalla principal (D-35); lo guardado no se toca.
        g_startupScreenArea = ScreenInfo::primaryAvailableSize();
        UiScale::applyBeforeApp(UiScale::fitLevel(UiScale::readSavedLevel(), g_startupScreenArea));
    }
    // Va antes que la QApplication para destruirse despues de ella: con las ventanas ya cerradas, les da tiempo a
    // terminar a los hilos de Disk Space (cortan enseguida). Si no, los objetos estaticos de la app se destruirian
    // mientras un hilo los usa. Con un disco que no contesta, no espera mas que esto.
    struct CleanupThreadsAtExit
    {
        ~CleanupThreadsAtExit() { CleanupThreads::waitForNone(3000); }
    } cleanupThreadsAtExit;
    QApplication app(argc, argv);
    setNames();
    UiScale::clearEnvironmentAfterApp();
    QApplication::setQuitOnLastWindowClosed(false);

    // Un arranque normal sin pantalla real (QT_QPA_PLATFORM=offscreen o minimal, sin ningun modo de
    // QA) no guarda configuracion: los settings pasan a memoria y lo que borra o abre algo del
    // sistema queda inerte, igual que en una corrida automatizada. Sin esto, una corrida asi escribia
    // el settings.ini real, el registro LGA y la clave Run. Ver core/RunMode.h.
    if (!automated && !LgaRunMode::canPersistConfig()) {
        AppSettings::useMemoryOnly();
        AutomatedRun::enable();
        LgaRunMode::logIfNotPersisting();
    }

    // Captura y medicion: salen antes del modo corto, de la instancia unica, de la bandeja, de los
    // atajos y del updater. No tocan nada de la copia que el usuario tiene abierta.
    if (automated) {
        // Ni leer ni escribir el settings.ini del usuario.
        AppSettings::useMemoryOnly();
        applyAppStyle(app);
        // --palette <id|code|archivo.json>: la paleta de la corrida. Sin el flag, la de fabrica (Violet), nunca la
        // que eligio quien usa la PC: capturas comparables. «code» deja los colores escritos en Theme.h.
        {
            const int paletteIndex = app.arguments().indexOf(QStringLiteral("--palette"));
            const QString palette = paletteIndex > 0 ? app.arguments().value(paletteIndex + 1) : Palette::defaultPreset();
            Palette::Data data;
            if (palette == QLatin1String("code")) {
                Palette::apply(Palette::factory());
            } else if (Palette::presetIds().contains(palette)) {
                Palette::applyPreset(palette);
            } else if (Palette::load(palette, &data)) {
                Palette::apply(data);
            } else {
                std::fprintf(stderr, "palette: unknown \"%s\"\n", qPrintable(palette));
                return 2;
            }
            Theme::refresh(app);
        }
        // --lang es: la captura en espanol (sin settings.ini no hay idioma guardado).
        const int langIndex = app.arguments().indexOf(QStringLiteral("--lang"));
        if (langIndex > 0) {
            I18n::setLanguage(I18n::fromCode(app.arguments().value(langIndex + 1)));
        }
        if (uiShot) {
            return runUiShot(app.arguments());
        }
        if (uiProbe) {
            return runUiProbe(app.arguments());
        }
        if (measureCycles) {
            return Measure::cycles(app.arguments());
        }
        if (measurePages) {
            return Measure::pages(app.arguments());
        }
        if (measureFonts) {
            return Measure::fonts(app.arguments());
        }
        if (notifyPreview) {
            return Measure::notifyPreview(app.arguments());
        }
        return Measure::idle(app.arguments());
    }

    // Modo corto (plan 4.5): un .nk o una URL que manda el sistema se atiende ANTES de la instancia
    // unica, sin ventana ni bandeja y sin tocar la copia residente. Si ninguna herramienta la
    // reclama, sigue como un arranque normal.
    const QString external = ExternalDispatch::firstPlainArgument(app.arguments());
    if (!external.isEmpty()) {
        applyAppStyle(app);
        FileSettingsStore store;
        // Los cuadros de este camino (navegador no disponible, NukeX no configurado) salen en el idioma elegido.
        I18n::setLanguage(I18n::fromCode(store.value(QStringLiteral("app/language")).toString()));
        // Y con la paleta elegida (la de fabrica si no hay ninguna), como la ventana.
        const QString palette = store.value(QStringLiteral("app/palette")).toString();
        if (Palette::applyPreset(Palette::presetIds().contains(palette) ? palette : Palette::defaultPreset())) {
            Theme::refresh(app);
        }
        const ExternalDispatch::Outcome outcome =
            ExternalDispatch::run(ModuleRegistry::all(), external, &store, /*dryRun=*/false);
        if (outcome.handled) {
            return outcome.exitCode;
        }
    }

    // Instancia unica. La segunda copia sin argumentos le pide a la residente que muestre la ventana.
    static QLockFile singleInstanceLock(singletonLockPath());
    const bool launchedByNotice = hasArg(argc, argv, "-Embedding") || hasArg(argc, argv, "--toast-activated");
    // --relaunch: la lanzo la copia que se reinicia (otro tamano de interfaz). Espera a que esa copia
    // termine de cerrar y suelte la instancia unica, y despues abre la ventana.
    const bool relaunch = hasArg(argc, argv, "--relaunch");
    if (!singleInstanceLock.tryLock(relaunch ? 20000 : 100)) {
        if (launchedByNotice) {
            // Windows lanzo esta copia por un click en un aviso, pero ya hay otra residente (de otro
            // exe: la anotacion apunta aca). El click se pierde; no se abre la ventana de la otra.
            qInfo() << "Lanzada por un aviso con otra copia residente; se sale sin hacer nada";
            return 0;
        }
        // Windows solo deja pasar al frente la ventana de otro proceso si el que tiene el foco (esta
        // copia, que lanzo el usuario) lo autoriza.
        WindowActivation::allowAnyProcessToActivate();
        const bool shown = SingleInstance::askResidentToShow();
        qInfo() << "LGA_MightyTools ya esta corriendo; se le pidio la ventana:" << shown;
        return 0;
    }

    // Registro compartido de las apps LGA (Doc_Registro_LGA.md de la Base). Desde un build no se
    // registra, a proposito; el false no es un error.
    LgaRegistry::registerThisApp(QStringLiteral("LGA_MightyTools"), QStringLiteral(MIGHTYTOOLS_VERSION));

    applyAppStyle(app);

    // Los clicks en los avisos, desde ya: con la app lanzada por Windows desde un aviso, el click
    // llega enseguida y queda guardado hasta que existen la bandeja y las herramientas. Solo si la
    // anotacion ante Windows es de este exe (si no, la escribe el primer aviso).
    if (launchedByNotice || ToastActivation::registeredForThisExe()) {
        ToastActivation::listen();
    }

    AppController::Options options;
    options.dryRunInput = hasArg(argc, argv, "--dry-run-input") || DebugFlags::isOn(QStringLiteral("dryRunInput"));
    // Desarrollo: MIGHTYTOOLS_PALETTE_EDITOR=1 abre el editor de paletas (dev/PaletteEditor.h) junto a la ventana;
    // cerrarlo cierra la app. Lo usa el lanzador de desarrollo, que antes cierra la instalada con --quit.
    options.paletteEditor = !qEnvironmentVariableIsEmpty("MIGHTYTOOLS_PALETTE_EDITOR");

    // El canal de la instancia unica escucha desde ya, aunque la bandeja no este lista: un pedido de
    // otra copia en ese rato queda anotado y la ventana se abre apenas existe.
    AppController *controller = nullptr;
    bool showPending = relaunch;
    EarlyFileOpens earlyFileOpens;
    app.installEventFilter(&earlyFileOpens);
    auto *server = new SingleInstanceServer(&app);
    QObject::connect(server, &SingleInstanceServer::showRequested, &app, [&controller, &showPending]() {
        if (controller) {
            controller->showSettings();
        } else {
            showPending = true;
        }
    });
    // --quit de otra copia: la misma salida que «Quit» de la bandeja (se lleva el icono de la bandeja).
    QObject::connect(server, &SingleInstanceServer::quitRequested, &app, [&controller]() {
        if (controller) {
            controller->quit();
        } else {
            QCoreApplication::quit();
        }
    });

    // Al arrancar con la sesion, el shell suele no tener la bandeja lista todavia. El reintento vive
    // DENTRO del event loop (nunca un loop bloqueante antes de exec(): el proceso quedaria sin
    // bombear mensajes y el shell lo mostraria colgado). Patron de FolderSwitch.
    constexpr int kTrayWaitMs = 90000;
    constexpr int kTrayPollMs = 500;
    int trayWaitedMs = 0;
    std::function<void()> pollTray;
    pollTray = [&app, &trayWaitedMs, &pollTray, options, &controller, &showPending, &earlyFileOpens]() {
        const bool trayReady = QSystemTrayIcon::isSystemTrayAvailable();
        if (trayReady || trayWaitedMs >= kTrayWaitMs) {
            AppController::Options start = options;
            if (trayReady) {
                if (trayWaitedMs > 0) {
                    qInfo() << "La bandeja tardo" << trayWaitedMs << "ms en estar disponible.";
                }
            } else {
                // Sin bandeja la app quedaria corriendo invisible y sin forma de llegar a ella salvo
                // abrir otra copia: se abre la ventana. Antes salia con 1, y un inicio con la sesion
                // en un shell lento perdia las herramientas prendidas de todo el dia.
                qWarning() << "No hay bandeja del sistema despues de esperar" << (kTrayWaitMs / 1000)
                           << "s; se abre la ventana para que la app no quede invisible.";
                start.openWindow = true;
            }
            start.openWindow = start.openWindow || showPending;
            controller = new AppController(start, &app);
            if (start.paletteEditor) {
                AppController *running = controller;
                running->showSettings();
                auto *editor = new PaletteEditor(PaletteEditor::folderFromEnvironment());
                editor->setAttribute(Qt::WA_DeleteOnClose);
                editor->onClosed = [running]() { running->quit(); };
                editor->show();
            }
            app.removeEventFilter(&earlyFileOpens);
            for (const QString &argument : std::as_const(earlyFileOpens.pending)) {
                const bool claimed = controller->openExternal(argument);
                qInfo() << "Archivo o link llegado durante el arranque:" << (claimed ? "atendido" : "ninguna herramienta lo reclama");
            }
            earlyFileOpens.pending.clear();
            qInfo() << "LGA_MightyTools" << MIGHTYTOOLS_VERSION << "iniciado.";
            logStartupDiagnostics();
            return;
        }
        trayWaitedMs += kTrayPollMs;
        QTimer::singleShot(kTrayPollMs, qApp, pollTray);
    };
    QTimer::singleShot(0, qApp, pollTray);

    const int code = app.exec();
    // El controlador se destruye ACA, con la app entera viva. Como hijo de la app se destruia adentro de
    // ~QApplication, ya sin qApp ni QGuiApplication: apagar las herramientas rearmaba el menu con iconos
    // (QPixmap aborta) y removeEventFilter sobre qApp daba SIGSEGV. En la Mac, un crash en cada salida y en cada
    // actualizacion (2026-12-06).
    // En nulo antes del delete: un pedido de otra copia que llegara mientras se apaga no lo encuentra a medias.
    AppController *closing = controller;
    controller = nullptr;
    delete closing;
    ToastActivation::stopListening();
    return code;
}
