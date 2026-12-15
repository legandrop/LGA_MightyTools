#include "platform/SystemPaths.h"

#include "core/AutomatedRun.h"

#include <QDebug>
#include <QFileInfo>
#include <QStringList>

#import <AppKit/AppKit.h>

// "Show in Finder" (macOS). Antes era `open -R <ruta>`, que mostraba una sola cosa y no hacia nada si la
// ruta ya no existia; y lo oculto (~/Library, una carpeta que empieza con punto) el Finder lo abre en su
// carpeta pero no lo puede elegir, asi que no se veia donde estaba.

namespace {

// La ruta existe (un enlace roto tambien cuenta: esta en el disco).
bool onDisk(const QString &path)
{
    const QFileInfo info(path);
    return info.exists() || info.isSymLink();
}

// La carpeta mas cercana que queda de una ruta que ya no existe.
QString closestFolder(QString path)
{
    while (!path.isEmpty() && path != QLatin1String("/")) {
        const QString parent = QFileInfo(path).path();
        if (parent == path) {
            break;
        }
        path = parent;
        if (QFileInfo(path).isDir()) {
            return path;
        }
    }
    return QStringLiteral("/");
}

} // namespace

namespace SystemPaths {

int revealInFileManager(const QStringList &paths)
{
    if (AutomatedRun::active()) {
        qInfo().noquote() << QStringLiteral("[SystemPaths] (automatizada, sin abrir) Finder en %1").arg(paths.join(QStringLiteral(" | ")));
        return 0;
    }
    int missing = 0;
    @autoreleasepool {
        NSWorkspace *workspace = [NSWorkspace sharedWorkspace];
        NSMutableArray<NSURL *> *select = [NSMutableArray array];
        QStringList open; // carpetas que se abren (no se pueden elegir, o son lo que queda de algo borrado)
        for (const QString &path : paths) {
            if (path.isEmpty()) {
                continue;
            }
            if (!onDisk(path)) {
                ++missing;
                const QString folder = closestFolder(path);
                if (!open.contains(folder)) {
                    open.append(folder);
                }
                continue;
            }
            NSURL *url = [NSURL fileURLWithPath:path.toNSString()];
            NSNumber *hidden = nil;
            [url getResourceValue:&hidden forKey:NSURLIsHiddenKey error:nil];
            if (hidden.boolValue) {
                // El Finder no elige lo oculto: una carpeta oculta se abre ella misma; de un archivo oculto,
                // su carpeta. (Un paquete no se abre asi: lanzaria la app.)
                const QFileInfo info(path);
                const bool folder = info.isDir() && !info.isSymLink() && ![workspace isFilePackageAtPath:path.toNSString()];
                const QString target = folder ? path : info.path();
                if (!open.contains(target)) {
                    open.append(target);
                }
                continue;
            }
            [select addObject:url];
        }
        if (select.count > 0) {
            [workspace activateFileViewerSelectingURLs:select];
        }
        for (const QString &folder : open) {
            // Una ventana del Finder parada en esa carpeta, sin nada elegido.
            if (![workspace selectFile:nil inFileViewerRootedAtPath:folder.toNSString()]) {
                qWarning().noquote() << QStringLiteral("[SystemPaths] El Finder no pudo abrir %1").arg(folder);
            }
        }
    }
    return missing;
}

} // namespace SystemPaths
