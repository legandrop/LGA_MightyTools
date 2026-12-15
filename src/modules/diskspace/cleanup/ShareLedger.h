#ifndef MIGHTYTOOLS_SHARELEDGER_H
#define MIGHTYTOOLS_SHARELEDGER_H

#include "modules/diskspace/cleanup/ScanTree.h"

#include <QStringView>

#include <unordered_map>
#include <unordered_set>
#include <vector>

// Espacio compartido de un escaneo: los archivos que son el MISMO contenido en disco (en APFS, un clon sin
// modificar o un enlace duro; DirEnumerator::Entry::shareId) se cuentan una sola vez.
//
// Sin esto, 64 copias temporales de un navegador que comparten sus bloques con el instalado figuraban como
// 115 GB (medido el 2026-12-15: borrarlas liberaba 1,5 GB), el total del escaneo pasaba lo usado del disco y
// "What changed" mostraba crecimientos que no existian.
//
// Como: el escaneo suma cada archivo entero, como siempre, y anota aca los que comparten. Al terminar la
// pasada (settle) cada grupo se queda con un "dueno" que sigue contando, y a los demas se les descuenta su
// peso del arbol (ScanTree::discountShared), que pasa a `shared` de su carpeta. El dueno es siempre el
// mismo para las mismas copias (la carpeta de ruta menor y, adentro, el inodo menor): dos escaneos dan
// los mismos pesos, sea cual sea el orden en que los hilos leyeron el disco. Si el dueno se borra o su
// carpeta se vuelve a leer, otro del grupo pasa a contar.
//
// No toma candados: todo se llama con el del motor (ScanEngine) tomado. En Windows nunca recibe nada.
class ShareLedger
{
public:
    // La clave del nombre de un archivo, para reconocerlo al borrarlo (no se guarda el nombre entero).
    static quint32 nameKey(QStringView name);
    // Un archivo que comparte, recien sumado entero a `dir`.
    void add(quint64 shareId, quint64 fileId, ScanTree::Index dir, quint64 bytes, quint32 nameKey);
    // Resuelve los grupos tocados desde el ultimo settle: elige dueno donde falta y descuenta a los demas.
    // Con `budgetMs` >= 0 corta al pasar ese tiempo y devuelve false si quedaron grupos: se llama de nuevo
    // (el motor suelta su candado entre un tramo y otro, para no frenar a la ventana).
    bool settle(ScanTree &tree, int budgetMs = -1);
    // `node` se va a borrar o a leer de nuevo: suelta lo anotado adentro. Va ANTES de tocar el arbol, y
    // despues (con el arbol ya cambiado, o al terminar la relectura) va settle.
    void dropInside(ScanTree &tree, ScanTree::Index node);
    // Se borro el archivo `nameKey` de `bytes` de `dir`. Devuelve lo que hay que restar del peso del arbol:
    // `bytes` (tambien si no compartia nada), o 0 si era una copia descontada (ya no pesaba). Despues va
    // settle.
    quint64 forgetFile(ScanTree &tree, ScanTree::Index dir, quint32 nameKey, quint64 bytes);
    // La carpeta del archivo que cuenta ese contenido; kNone si no hay grupo o esta sin resolver.
    ScanTree::Index ownerDir(quint64 shareId) const;
    bool isEmpty() const { return m_groups.empty(); }
    // Cuantas copias estan descontadas (QA).
    int discountedCount() const;

private:
    struct Record
    {
        quint64 fileId = 0;
        ScanTree::Index dir = ScanTree::kNone;
        quint32 nameKey = 0;
        quint64 bytes = 0;
        bool discounted = false; ///< su peso ya no esta en el arbol
    };
    struct Group
    {
        std::vector<Record> records;
        int owner = -1; ///< indice en `records` del que cuenta; -1: sin resolver
        // Contra que carpeta se calculo `shared` de los descontados (el dueno de ese momento, aunque ya
        // no este).
        ScanTree::Index against = ScanTree::kNone;
    };

    std::unordered_map<quint64, Group> m_groups;
    std::unordered_set<quint64> m_dirty;
    // Que grupos tienen (o tuvieron) un archivo en cada carpeta: para no recorrer todos los grupos al
    // borrar. Es una pista: puede nombrar grupos que ya no estan o repetir uno.
    std::unordered_map<ScanTree::Index, std::vector<quint64>> m_byDir;
    void dropRecords(ScanTree &tree, quint64 shareId, ScanTree::Index node);
};

#endif // MIGHTYTOOLS_SHARELEDGER_H
