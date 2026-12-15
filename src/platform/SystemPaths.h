#ifndef MIGHTYTOOLS_SYSTEMPATHS_H
#define MIGHTYTOOLS_SYSTEMPATHS_H

#include <QSet>
#include <QString>
#include <QStringList>

// Lo que la limpieza de Disk Space necesita saber del sistema: donde viven las carpetas del usuario
// (para las reglas), cuales no se tocan nunca, que programas corren, y como mostrar algo en el
// explorador de archivos.
//  - Windows (platform/win/SystemPathsWin.cpp): SHGetKnownFolderPath (las carpetas reales, aunque esten
//    movidas a otro disco o a OneDrive), toolhelp, SHOpenFolderAndSelectItems.
//  - macOS (platform/mac/SystemPathsMac.cpp): las carpetas de ~/Library, libproc, `open -R`, y el acceso
//    total al disco (D-43): sin el, el escaneo no entra a lo que protege la privacidad de macOS.
namespace SystemPaths {

// La limpieza esta disponible en esta plataforma.
bool cleanupSupported();

// Bases de las reglas de limpieza. Rutas con los separadores del sistema; vacia la que no existe.
struct CleanupBases
{
    QString profile;        ///< C:\Users\<usuario>
    QString documents;      ///< Documentos del usuario (puede no estar dentro del perfil)
    QString localAppData;   ///< ...\AppData\Local
    QString roamingAppData; ///< ...\AppData\Roaming
    QString temp;           ///< la carpeta temporal del usuario
    QString systemRoot;     ///< C:\Windows
    // macOS (vacias en Windows)
    QString library;    ///< ~/Library
    QString caches;     ///< ~/Library/Caches
    QString appSupport; ///< ~/Library/Application Support
    // Carpetas de cache que el usuario movio con una variable de entorno (vacias si no).
    QString uvCacheDir;   ///< UV_CACHE_DIR
    QString pipCacheDir;  ///< PIP_CACHE_DIR
    QString cargoHome;    ///< CARGO_HOME
};
CleanupBases cleanupBases();

// Carpetas que nunca se borran ellas mismas ni se vacian enteras: la raiz de cada unidad, el perfil,
// sus carpetas conocidas (Escritorio, Documentos, Descargas, Imagenes, Musica, Videos), AppData y sus
// tres ramas, la carpeta de usuarios y la temporal.
QStringList protectedFolders();
// Arboles en los que no se borra NADA desde la ventana: Windows, Program Files, ProgramData, la carpeta
// desde la que corre la app y la de sus ajustes.
QStringList protectedTrees();
// Las unicas carpetas de cache dentro de esos arboles que si se pueden vaciar (DeleteGuard::allowedTrees):
// en Windows, los modelos que Topaz Video baja a ProgramData. Rutas exactas; en mac, ninguna.
QStringList protectedTreeExceptions();
// Carpetas sincronizadas con la nube (OneDrive): borrar ahi borra en todos los dispositivos.
QStringList cloudFolders();

// Nombres de los programas que corren, en minusculas y sin ".exe".
QSet<QString> runningPrograms();

// Carpetas en las que el escaneo no entra (cuentan como "sin acceso"). En macOS, sin acceso total al
// disco, las que protege la privacidad del sistema: entrar mostraria un cartel por carpeta (D-43). En
// Windows, ninguna.
QStringList scanExclusions();
// macOS: la app tiene acceso total al disco. En Windows siempre true.
bool hasFullDiskAccess();
// macOS: abre Ajustes en Privacidad > Acceso total al disco y muestra la app en el Finder para arrastrarla a
// la lista (macOS no la suma sola). Inerte en una corrida automatizada.
void openFullDiskAccessSettings();

// Abre el explorador de archivos con esos items seleccionados: los de una misma carpeta, juntos en una
// ventana. De lo que ya no existe se muestra la carpeta mas cercana que quede, y en macOS lo oculto (que el
// Finder no puede elegir) se abre en vez de elegirse. Devuelve cuantos ya no existian. Inerte en una
// corrida automatizada (devuelve 0).
int revealInFileManager(const QStringList &paths);
// Abre la pantalla de limpieza del sistema (Windows: Configuracion > Almacenamiento). Inerte en una
// corrida automatizada.
void openSystemCleanup();

} // namespace SystemPaths

#endif // MIGHTYTOOLS_SYSTEMPATHS_H
