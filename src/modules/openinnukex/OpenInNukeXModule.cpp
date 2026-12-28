#include "modules/openinnukex/OpenInNukeXModule.h"
#include "modules/openinnukex/NukeBridge.h"
#include "core/I18n.h"

#include "app/ModuleContext.h"
#include "modules/openinnukex/OpenInNukeXDescriptor.h"
#include "modules/openinnukex/OpenInNukeXMessages.h"
#include "modules/openinnukex/OpenInNukeXPanel.h"
#include "modules/openinnukex/OpenInNukeXOperations.h"

#ifdef Q_OS_WIN
#include "modules/openinnukex/win/WinFileAssociation.h"
#elif defined(Q_OS_MACOS)
#include "modules/openinnukex/mac/MacFileAssociation.h"
#endif

#include <QDialog>
#include <QTimer>
#include <QWidget>

namespace {
// Despues de arrancar: el aviso no compite con el resto del inicio de sesion.
constexpr int kBridgeNoticeDelayMs = 8000;
} // namespace

OpenInNukeXModule::OpenInNukeXModule(ModuleContext &context)
    : Module(context)
{
}

void OpenInNukeXModule::start()
{
    // Nada residente en Windows (plan 4.3): ni atajos, ni hooks, ni timers que se repitan. El escaneo
    // de versiones corre recien cuando se abre el panel (OpenInNukeXPanel se construye en createPanel()).
    //
    // Lo unico al arrancar la app: mirar UNA vez si el bridge instalado quedo viejo. Actualizar la app
    // no actualiza lo que ya esta en la .nuke, y el chip del panel solo lo ve quien entra. Si la
    // herramienta la prende el usuario, el panel ya esta a la vista: no hace falta avisar.
    if (context().startingWithApp() && !context().automatedRun() && !context().captureMode()) {
        m_bridgeNoticeTimer = new QTimer(this);
        m_bridgeNoticeTimer->setSingleShot(true);
        connect(m_bridgeNoticeTimer, &QTimer::timeout, this, &OpenInNukeXModule::notifyOutdatedBridge);
        m_bridgeNoticeTimer->start(kBridgeNoticeDelayMs);
    }
}

void OpenInNukeXModule::notifyOutdatedBridge()
{
    // Nunca delete: corre adentro del timeout de ese mismo timer.
    m_bridgeNoticeTimer->deleteLater();
    m_bridgeNoticeTimer = nullptr;
    OpenInNukeXMessage notice;
    if (OpenInNukeXMessages::outdatedBridgeNotice(NukeBridge::inspect(NukeBridge::currentNukeDirectory()), &notice)) {
        // El click en el aviso abre el panel de esta herramienta, donde esta Reinstall.
        context().notify(notice.title, notice.text, ModuleContext::NoticeIcon::Warning, 0);
    }
}

void OpenInNukeXModule::stop()
{
    delete m_bridgeNoticeTimer;
    m_bridgeNoticeTimer = nullptr;
    // Idempotente y simetrico con start(). Lo apagado no consume: los resultados pendientes se descartan y
    // OpenInNukeXOperations se destruye ahora, o al terminar lo que tenga en curso.
    OpenInNukeXOperations::shutdownIfIdle();
}

ModuleStatus OpenInNukeXModule::status() const
{
    ModuleStatus result;

    // Captura (--ui-shot, --ui-probe): nunca se lee el sistema real. La fila de la barra lateral
    // tiene que coincidir con lo que applyCaptureState() le dejo al panel (mismo criterio que
    // OpenInNukeXPanel: "first-time" es la unica ficha "no asociada").
    if (context().captureMode()) {
        if (m_pendingCaptureState == QStringLiteral("old-client")) {
            result.tone = ModuleTone::Attention;
            result.text = I18n::tr("Old client still installed");
            return result;
        }
        if (m_pendingCaptureState == QStringLiteral("bridge-update")) {
            result.tone = ModuleTone::Attention;
            result.text = I18n::tr("Bridge outdated");
            return result;
        }
        const bool associated = m_pendingCaptureState != QStringLiteral("first-time");
        result.tone = associated ? ModuleTone::Active : ModuleTone::Attention;
        result.text = associated ? I18n::tr("Associated") : I18n::tr("Not associated");
        return result;
    }

#ifdef Q_OS_WIN
    if (WinFileAssociation::isOldClientInstalled()) {
        result.tone = ModuleTone::Attention;
        result.text = I18n::tr("Old client still installed");
        return result;
    }
    const bool associated = WinFileAssociation::isNkAssociatedWithUs();
#elif defined(Q_OS_MACOS)
    const bool associated = MacFileAssociation::isDefaultNkHandler();
#else
    const bool associated = false;
#endif

    const NukeBridge::Status bridge = NukeBridge::inspect(NukeBridge::currentNukeDirectory());
    if (!associated) {
        result.tone = ModuleTone::Attention;
        result.text = I18n::tr("Not associated");
    } else if (!bridge.installed()) {
        // La herramienta necesita las dos cosas: la asociacion y el bridge dentro de Nuke (Lega, 2026-10-02).
        result.tone = ModuleTone::Attention;
        result.text = I18n::tr("Bridge missing");
    } else if (NukeBridge::chipState(bridge) == NukeBridge::ChipState::UpdateAvailable) {
        result.tone = ModuleTone::Attention;
        result.text = I18n::tr("Bridge outdated");
    } else {
        result.tone = ModuleTone::Active;
        result.text = I18n::tr("Associated");
    }
    return result;
}

QWidget *OpenInNukeXModule::createPanel(QWidget *parent)
{
    auto *panel = new OpenInNukeXPanel(context(), parent);
    // En captura, applyCaptureState() se llamo ANTES de que el panel existiera (Module.h: el
    // arnes fija el estado y RECIEN DESPUES pide el panel); se aplica ahora que existe.
    if (context().captureMode() && !m_pendingCaptureState.isEmpty()
        && m_pendingCaptureState != QStringLiteral("launcher-notice")) {
        panel->applyCaptureState(m_pendingCaptureState);
    }
    m_panel = panel;
    connect(panel, &OpenInNukeXPanel::oldClientStateChanged, this, &Module::statusChanged);
    connect(panel, &OpenInNukeXPanel::bridgeStateChanged, this, &Module::statusChanged);
    // Un panel nuevo pudo retomar una desinstalacion que termino sin panel: la fila de la barra se vuelve a leer.
    emit statusChanged();
    return panel;
}

ExternalResult OpenInNukeXModule::handleExternal(const ExternalRequest &request)
{
    // Misma logica que el modo corto de Windows (ver OpenInNukeXDescriptor::runExternal): la app
    // residente de mac la usa con el modulo prendido, sin salir del proceso al terminar.
    return openInNukeXRunExternal(request);
}

QStringList OpenInNukeXModule::captureStates() const
{
    // Los 11 estados del panel (OpenInNukeXPanel::captureStates()) mas "launcher-notice", que
    // arma createCaptureWidget() en vez de pasar por el panel.
    QStringList states = OpenInNukeXPanel::captureStates();
    states << QStringLiteral("launcher-notice");
    return states;
}

bool OpenInNukeXModule::applyCaptureState(const QString &state)
{
    if (!captureStates().contains(state)) {
        return false;
    }
    m_pendingCaptureState = state;
    // Si el panel YA existe (poco frecuente: normalmente esto llega antes de createPanel()),
    // se le aplica en el acto.
    if (m_panel && state != QStringLiteral("launcher-notice")) {
        return m_panel->applyCaptureState(state);
    }
    return true;
}

QWidget *OpenInNukeXModule::createCaptureWidget(const QString &state, QWidget *parent)
{
    if (state == QStringLiteral("launcher-notice")) {
        // Solo construccion (sin exec()/show(), Module.h): el mismo cartel que showLaunchNotice()
        // pero con el timer parado, para que la captura sea un instante fijo ("Closing in 3
        // seconds").
        return OpenInNukeXMessages::buildLaunchNoticeWidget(parent);
    }
    return nullptr; // el resto de los estados son del panel (createPanel()), no un widget aparte.
}
