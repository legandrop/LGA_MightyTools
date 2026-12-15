#include "platform/SystemPaths.h"

#include "core/AppSettings.h"
#include "core/AutomatedRun.h"
#include "platform/FileSystemOps.h"

#include <QCoreApplication>
#include <QDebug>
#include <QDir>
#include <QFileInfo>
#include <QHash>
#include <QStorageInfo>

#include <windows.h>
#include <knownfolders.h>
#include <shlobj.h>
#include <tlhelp32.h>

namespace {

QString known(REFKNOWNFOLDERID id)
{
    PWSTR raw = nullptr;
    QString path;
    if (SUCCEEDED(SHGetKnownFolderPath(id, 0, nullptr, &raw)) && raw) {
        path = QString::fromWCharArray(raw);
    }
    if (raw) {
        CoTaskMemFree(raw);
    }
    return path;
}

// La ruta real si existe (nombres largos, sin subst); si no, la misma, limpia.
QString real(const QString &path)
{
    if (path.isEmpty()) {
        return QString();
    }
    const QString canonical = FileSystemOps::canonicalPath(path);
    return canonical.isEmpty() ? QDir::toNativeSeparators(QDir::cleanPath(path)) : canonical;
}

void add(QStringList &list, const QString &path)
{
    const QString value = real(path);
    if (!value.isEmpty() && !list.contains(value, Qt::CaseInsensitive)) {
        list.append(value);
    }
}

QString env(const char *name)
{
    return qEnvironmentVariable(name);
}

} // namespace

namespace SystemPaths {

bool cleanupSupported()
{
    return true;
}

CleanupBases cleanupBases()
{
    CleanupBases bases;
    bases.profile = real(known(FOLDERID_Profile));
    bases.documents = real(known(FOLDERID_Documents));
    bases.localAppData = real(known(FOLDERID_LocalAppData));
    bases.roamingAppData = real(known(FOLDERID_RoamingAppData));
    // %TEMP% puede venir en formato corto (8.3): real() lo deja en su forma larga.
    bases.temp = real(QDir::tempPath());
    bases.systemRoot = real(known(FOLDERID_Windows));
    bases.uvCacheDir = real(env("UV_CACHE_DIR"));
    bases.pipCacheDir = real(env("PIP_CACHE_DIR"));
    bases.cargoHome = real(env("CARGO_HOME"));
    return bases;
}

QStringList protectedFolders()
{
    QStringList list;
    for (const QStorageInfo &storage : QStorageInfo::mountedVolumes()) {
        add(list, storage.rootPath());
    }
    for (REFKNOWNFOLDERID id : {FOLDERID_UserProfiles, FOLDERID_Profile, FOLDERID_Public, FOLDERID_Desktop, FOLDERID_Documents,
                                FOLDERID_Downloads, FOLDERID_Pictures, FOLDERID_Music, FOLDERID_Videos, FOLDERID_RoamingAppData,
                                FOLDERID_LocalAppData, FOLDERID_LocalAppDataLow}) {
        add(list, known(id));
    }
    // AppData: la carpeta madre de Roaming.
    const QString roaming = known(FOLDERID_RoamingAppData);
    if (!roaming.isEmpty()) {
        add(list, QFileInfo(roaming).absolutePath());
    }
    add(list, QDir::tempPath());
    return list;
}

QStringList protectedTrees()
{
    QStringList list;
    for (REFKNOWNFOLDERID id : {FOLDERID_Windows, FOLDERID_ProgramFiles, FOLDERID_ProgramFilesX86, FOLDERID_ProgramFilesX64,
                                FOLDERID_ProgramData}) {
        add(list, known(id));
    }
    // La carpeta desde la que corre la app y la de sus ajustes: tampoco sus archivos, uno por uno.
    add(list, QCoreApplication::applicationDirPath());
    add(list, QFileInfo(AppSettings::filePath()).absolutePath());
    return list;
}

QStringList protectedTreeExceptions()
{
    // Los modelos de IA que Topaz Video baja por su cuenta (con el usuario como dueno) a
    // ProgramData\Topaz Labs LLC\<app>\models\models. Al lado, en ...\models, quedan sus definiciones y
    // `auth.tpz`: eso sigue protegido.
    // Cada excepcion, en su ruta real, tiene que ser una carpeta de verdad (no un enlace) DENTRO de la
    // ProgramData real: si un tramo lleva a otro lado, se descarta.
    QStringList list;
    const QString programData = FileSystemOps::canonicalPath(known(FOLDERID_ProgramData));
    if (programData.isEmpty()) {
        return list;
    }
    const QString inside = programData.endsWith(QLatin1Char('\\')) ? programData : programData + QLatin1Char('\\');
    for (const char *app : {"Topaz Video", "Topaz Video AI"}) {
        const QString models = FileSystemOps::canonicalPath(
            QDir(programData).filePath(QStringLiteral("Topaz Labs LLC/%1/models/models").arg(QLatin1String(app))));
        if (!models.isEmpty() && FileSystemOps::kind(models) == FileSystemOps::Kind::Dir && models.startsWith(inside, Qt::CaseInsensitive)
            && !list.contains(models, Qt::CaseInsensitive)) {
            list.append(models);
        }
    }
    return list;
}

QStringList cloudFolders()
{
    QStringList list;
    add(list, known(FOLDERID_SkyDrive));
    for (const char *name : {"OneDrive", "OneDriveConsumer", "OneDriveCommercial"}) {
        add(list, env(name));
    }
    return list;
}

QSet<QString> runningPrograms()
{
    QSet<QString> names;
    const HANDLE snapshot = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snapshot == INVALID_HANDLE_VALUE) {
        return names;
    }
    PROCESSENTRY32W entry;
    entry.dwSize = sizeof(entry);
    if (Process32FirstW(snapshot, &entry)) {
        do {
            QString name = QString::fromWCharArray(entry.szExeFile).toLower();
            if (name.endsWith(QLatin1String(".exe"))) {
                name.chop(4);
            }
            names.insert(name);
        } while (Process32NextW(snapshot, &entry));
    }
    CloseHandle(snapshot);
    return names;
}

QStringList scanExclusions()
{
    return {};
}

bool hasFullDiskAccess()
{
    return true;
}

void openFullDiskAccessSettings()
{
}

int revealInFileManager(const QStringList &paths)
{
    if (AutomatedRun::active()) {
        qInfo().noquote() << QStringLiteral("[SystemPaths] (automatizada, sin abrir) explorador en %1").arg(paths.join(QStringLiteral(" | ")));
        return 0;
    }
    // Por carpeta, en el orden pedido: una ventana por carpeta, con todo lo suyo elegido.
    int missing = 0;
    QStringList parents;
    QHash<QString, QStringList> byParent;
    for (const QString &raw : paths) {
        QString path = QDir::toNativeSeparators(QDir::cleanPath(raw));
        if (path.isEmpty()) {
            continue;
        }
        if (!QFileInfo::exists(path)) {
            // Ya no existe: se muestra la carpeta mas cercana que quede.
            ++missing;
            QString up = path;
            bool found = false;
            while (true) {
                const QString parent = QDir::toNativeSeparators(QFileInfo(up).absolutePath());
                if (parent.isEmpty() || parent.compare(up, Qt::CaseInsensitive) == 0) {
                    break;
                }
                up = parent;
                if (QFileInfo(up).isDir()) {
                    found = true;
                    break;
                }
            }
            if (!found) {
                continue;
            }
            path = up;
        }
        QString parent = QDir::toNativeSeparators(QFileInfo(path).absolutePath()).toLower();
        if (parent.compare(path, Qt::CaseInsensitive) == 0) {
            // La raiz de un disco es su propia "madre": va en un grupo aparte. Junto con una carpeta suya,
            // la carpeta madre saldria de quitarle el ultimo tramo a la raiz (Este equipo) y el Explorador no
            // abriria nada.
            parent.prepend(QLatin1Char('|'));
        }
        if (!byParent.contains(parent)) {
            parents.append(parent);
        }
        if (!byParent[parent].contains(path, Qt::CaseInsensitive)) {
            byParent[parent].append(path);
        }
    }
    for (const QString &parent : parents) {
        const QStringList items = byParent.value(parent);
        QList<PIDLIST_ABSOLUTE> pidls;
        for (const QString &item : items) {
            if (PIDLIST_ABSOLUTE pidl = ILCreateFromPathW(reinterpret_cast<LPCWSTR>(item.utf16()))) {
                pidls.append(pidl);
            } else {
                qWarning().noquote() << QStringLiteral("[SystemPaths] El explorador no reconoce %1 (ruta muy larga?)").arg(item);
            }
        }
        if (pidls.size() == 1) {
            // Uno solo: el item mismo, y el Explorador abre su carpeta con el elegido (sirve tambien para la
            // raiz de un disco, que no tiene carpeta madre).
            SHOpenFolderAndSelectItems(pidls.first(), 0, nullptr, 0);
        } else if (pidls.size() > 1) {
            // Varios de una misma carpeta: la carpeta, y cada uno por su ultimo tramo.
            PIDLIST_ABSOLUTE folder = ILClone(pidls.first());
            if (folder && ILRemoveLastID(folder)) {
                QList<LPCITEMIDLIST> children;
                for (PIDLIST_ABSOLUTE pidl : pidls) {
                    children.append(ILFindLastID(pidl));
                }
                SHOpenFolderAndSelectItems(folder, UINT(children.size()), children.data(), 0);
            }
            if (folder) {
                ILFree(folder);
            }
        }
        for (PIDLIST_ABSOLUTE pidl : pidls) {
            ILFree(pidl);
        }
    }
    return missing;
}

void openSystemCleanup()
{
    if (AutomatedRun::active()) {
        qInfo() << "[SystemPaths] (automatizada, sin abrir) limpieza de Windows";
        return;
    }
    ShellExecuteW(nullptr, L"open", L"ms-settings:storagesense", nullptr, nullptr, SW_SHOWNORMAL);
}

} // namespace SystemPaths
