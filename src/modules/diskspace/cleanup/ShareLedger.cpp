#include "modules/diskspace/cleanup/ShareLedger.h"

#include <QHash>
#include <QString>

#include <algorithm>
#include <chrono>

quint32 ShareLedger::nameKey(QStringView name)
{
    return quint32(qHash(name, size_t(0x5eed))); // semilla fija: la misma clave al anotar y al borrar
}

void ShareLedger::add(quint64 shareId, quint64 fileId, ScanTree::Index dir, quint64 bytes, quint32 nameKey)
{
    if (shareId == 0 || dir == ScanTree::kNone || bytes == 0) {
        return;
    }
    Record record;
    record.fileId = fileId;
    record.dir = dir;
    record.bytes = bytes;
    record.nameKey = nameKey;
    m_groups[shareId].records.push_back(record);
    m_byDir[dir].push_back(shareId);
    m_dirty.insert(shareId);
}

bool ShareLedger::settle(ScanTree &tree, int budgetMs)
{
    const auto started = std::chrono::steady_clock::now();
    int sinceCheck = 0;
    // La ruta de una carpeta se arma una vez: en un grupo de decenas de copias se compara muchas veces.
    QHash<ScanTree::Index, QString> paths;
    // (Devuelve una copia: una referencia al QHash no sobrevive a la insercion siguiente.)
    const auto pathOf = [&](ScanTree::Index dir) -> QString {
        auto it = paths.find(dir);
        if (it == paths.end()) {
            it = paths.insert(dir, tree.path(dir));
        }
        return it.value();
    };

    while (!m_dirty.empty()) {
        if (budgetMs >= 0 && ++sinceCheck >= 32) {
            sinceCheck = 0;
            if (std::chrono::steady_clock::now() - started >= std::chrono::milliseconds(budgetMs)) {
                return false;
            }
        }
        const quint64 id = *m_dirty.begin();
        m_dirty.erase(m_dirty.begin());
        const auto found = m_groups.find(id);
        if (found == m_groups.end()) {
            continue;
        }
        Group &group = found->second;
        if (group.records.empty()) {
            m_groups.erase(found);
            continue;
        }
        if (group.owner < 0) {
            // Sin dueno (grupo nuevo, o el que contaba se fue): siempre el mismo para las mismas copias.
            int best = 0;
            for (int i = 1; i < int(group.records.size()); ++i) {
                const Record &a = group.records[size_t(i)];
                const Record &b = group.records[size_t(best)];
                if (a.dir == b.dir) {
                    if (a.fileId < b.fileId) {
                        best = i;
                    }
                    continue;
                }
                const int order = pathOf(a.dir).compare(pathOf(b.dir));
                if (order < 0 || (order == 0 && a.fileId < b.fileId)) {
                    best = i;
                }
            }
            Record &owner = group.records[size_t(best)];
            const ScanTree::Index before = group.against;
            if (owner.discounted) {
                tree.restoreShared(owner.dir, owner.bytes, before);
                owner.discounted = false;
            }
            // Los que ya estaban descontados lo estaban contra el dueno anterior.
            for (int i = 0; i < int(group.records.size()); ++i) {
                Record &record = group.records[size_t(i)];
                if (i != best && record.discounted) {
                    tree.adjustShared(record.dir, record.bytes, before, false);
                    tree.adjustShared(record.dir, record.bytes, owner.dir, true);
                }
            }
            group.owner = best;
            group.against = owner.dir;
        }
        for (int i = 0; i < int(group.records.size()); ++i) {
            Record &record = group.records[size_t(i)];
            if (i != group.owner && !record.discounted) {
                tree.discountShared(record.dir, record.bytes, group.against);
                record.discounted = true;
            }
        }
    }
    return true;
}

// Suelta del grupo `shareId` los archivos que estan en `node` o adentro.
void ShareLedger::dropRecords(ScanTree &tree, quint64 shareId, ScanTree::Index node)
{
    const auto found = m_groups.find(shareId);
    if (found == m_groups.end()) {
        return;
    }
    Group &group = found->second;
    bool touched = false;
    for (int i = int(group.records.size()) - 1; i >= 0; --i) {
        const Record record = group.records[size_t(i)];
        if (!tree.isInside(record.dir, node)) {
            continue;
        }
        if (record.discounted) {
            tree.adjustShared(record.dir, record.bytes, group.against, false);
        }
        group.records.erase(group.records.begin() + i);
        if (i == group.owner) {
            group.owner = -1;
        } else if (i < group.owner) {
            --group.owner;
        }
        touched = true;
    }
    if (touched) {
        m_dirty.insert(shareId);
    }
}

void ShareLedger::dropInside(ScanTree &tree, ScanTree::Index node)
{
    if (node == ScanTree::kNone || m_groups.empty()) {
        return;
    }
    // Solo los grupos con algo en las carpetas de ese subarbol (m_byDir), no todos: al terminar una
    // limpieza esto se llama una vez por carpeta borrada, en el hilo de la ventana.
    std::vector<ScanTree::Index> pending{node};
    while (!pending.empty()) {
        const ScanTree::Index dir = pending.back();
        pending.pop_back();
        const auto ids = m_byDir.find(dir);
        if (ids != m_byDir.end()) {
            const std::vector<quint64> list = std::move(ids->second);
            m_byDir.erase(ids);
            for (const quint64 id : list) {
                dropRecords(tree, id, dir);
            }
        }
        for (ScanTree::Index child = tree.node(dir).firstChild; child != ScanTree::kNone; child = tree.node(child).nextSibling) {
            pending.push_back(child);
        }
    }
}

quint64 ShareLedger::forgetFile(ScanTree &tree, ScanTree::Index dir, quint32 nameKey, quint64 bytes)
{
    const auto ids = m_byDir.find(dir);
    if (ids == m_byDir.end()) {
        return bytes; // en esa carpeta nada comparte
    }
    // Por carpeta, nombre y peso: otro archivo del mismo peso en la carpeta no es este. Si dos coinciden
    // en todo (misma clave de nombre), se suelta primero el descontado: la cuenta total da lo mismo.
    Group *hit = nullptr;
    quint64 hitId = 0;
    int hitIndex = -1;
    for (const quint64 id : ids->second) {
        const auto found = m_groups.find(id);
        if (found == m_groups.end()) {
            continue;
        }
        Group &group = found->second;
        for (int i = 0; i < int(group.records.size()); ++i) {
            const Record &record = group.records[size_t(i)];
            if (record.dir != dir || record.nameKey != nameKey || record.bytes != bytes) {
                continue;
            }
            if (!hit || record.discounted) {
                hit = &group;
                hitId = id;
                hitIndex = i;
            }
        }
        if (hit && hit->records[size_t(hitIndex)].discounted) {
            break;
        }
    }
    if (!hit) {
        return bytes;
    }
    const Record record = hit->records[size_t(hitIndex)];
    if (record.discounted) {
        tree.adjustShared(record.dir, record.bytes, hit->against, false);
    }
    hit->records.erase(hit->records.begin() + hitIndex);
    if (hitIndex == hit->owner) {
        hit->owner = -1;
    } else if (hitIndex < hit->owner) {
        --hit->owner;
    }
    m_dirty.insert(hitId);
    return record.discounted ? 0 : bytes;
}

ScanTree::Index ShareLedger::ownerDir(quint64 shareId) const
{
    const auto it = m_groups.find(shareId);
    if (it == m_groups.end() || it->second.owner < 0) {
        return ScanTree::kNone;
    }
    return it->second.records[size_t(it->second.owner)].dir;
}

int ShareLedger::discountedCount() const
{
    int count = 0;
    for (const auto &entry : m_groups) {
        for (const Record &record : entry.second.records) {
            count += record.discounted ? 1 : 0;
        }
    }
    return count;
}
