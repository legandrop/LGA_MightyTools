#include "modules/diskspace/cleanup/SizeListView.h"

#include "modules/diskspace/DiskSpace.h"
#include "platform/WindowFrame.h"
#include "ui/CustomTooltip.h"
#include "ui/Theme.h"

#include <QCursor>
#include <QtMath>
#include <QMouseEvent>
#include <QPainter>
#include <QScrollBar>

namespace {

// Medidas del canvas (`.lhead`, `.lrow`): 16 de relleno a los lados, 12 entre columnas, 18 por nivel,
// la flecha en una caja de 16 y 6 entre las piezas del nombre.
constexpr int kPadX = 16;
constexpr int kColumnGap = 12;
constexpr int kIndent = 18;
constexpr int kExpander = 16;
constexpr int kPartGap = 6;
constexpr int kIcon = 14;
constexpr int kShareText = 34;

// Ancho de un texto redondeado hacia arriba. Con el tamano de interfaz 1 o 2 (factor 1,1 o 1,2) los
// anchos tienen decimales: con el entero redondeado, un nombre de 520,4 px recibia 520 y elidedText,
// que mide exacto, lo cortaba en su ultima letra aunque sobrara lugar.
int textWidth(const QFont &font, const QString &text)
{
    return qCeil(QFontMetricsF(font).horizontalAdvance(text));
}

QFont headerFont()
{
    QFont font = Theme::uiFont(11);
    font.setCapitalization(QFont::AllUppercase);
    font.setLetterSpacing(QFont::AbsoluteSpacing, 0.66); // .06em a 11 px
    return font;
}

} // namespace

SizeListView::SizeListView(QWidget *parent)
    : QAbstractScrollArea(parent)
{
    setObjectName(QStringLiteral("sizeList"));
    setFrameShape(QFrame::NoFrame);
    setFocusPolicy(Qt::NoFocus);
    setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    viewport()->setMouseTracking(true);
    viewport()->setAutoFillBackground(false);
    verticalScrollBar()->setSingleStep(kRowHeight);
    m_tipAnchor = new QWidget(viewport());
    m_tipAnchor->setAttribute(Qt::WA_TransparentForMouseEvents);
    m_tipAnchor->setAttribute(Qt::WA_NoSystemBackground);
    m_tipAnchor->setGeometry(0, 0, 0, 0);
}

void SizeListView::setColumns(const QString &nameTitle, const QList<SizeListColumn> &columns)
{
    m_nameTitle = nameTitle;
    m_columns = columns;
    // Una columna nunca es mas angosta que su titulo con la flecha del orden (en espanol son mas
    // largos): se ensancha y las demas se corren, en vez de cortarlo. Cualquiera puede llevar la flecha.
    const QFontMetrics metrics(headerFont());
    for (SizeListColumn &column : m_columns) {
        column.width = qMax(column.width, metrics.horizontalAdvance(column.title + QStringLiteral(" ↓")) + 2);
    }
    if (m_sortColumn >= int(m_columns.size())) {
        m_sortColumn = 0;
    }
    viewport()->update();
}

void SizeListView::setSort(int column, bool descending)
{
    m_sortColumn = column;
    m_sortDescending = descending;
    viewport()->update();
}

QString SizeListView::headerTitle(const QString &title, int column) const
{
    if (column != m_sortColumn) {
        return title;
    }
    return title + (m_sortDescending ? QStringLiteral(" ↓") : QStringLiteral(" ↑"));
}

int SizeListView::headerColumnAt(int x) const
{
    const int columnsStart = columnsLeft();
    if (x >= kPadX && x < columnsStart) {
        return kNameColumn;
    }
    // Cada columna toma tambien el espacio a su izquierda: el titulo va contra el borde derecho.
    int columnX = columnsStart;
    for (int c = 0; c < m_columns.size(); ++c) {
        const int right = columnX + kColumnGap + m_columns.at(c).width;
        if (x >= columnX && x < right) {
            return c;
        }
        columnX = right;
    }
    return kNoColumn;
}

void SizeListView::setRows(const QList<SizeListRow> &rows)
{
    // Si la fila bajo el mouse sigue siendo la misma, su tooltip (visible o por aparecer) se queda:
    // durante un escaneo la lista se rearma cinco veces por segundo.
    const QString tipId = m_tipRow >= 0 && m_tipRow < m_rows.size() ? m_rows.at(m_tipRow).id : QString();
    const bool keepTip = !tipId.isEmpty() && m_tipRow < rows.size() && rows.at(m_tipRow).id == tipId;
    m_rows = rows;
    // De lo elegido queda lo que sigue existiendo.
    QSet<QString> alive;
    for (const SizeListRow &row : m_rows) {
        if (m_selected.contains(row.id)) {
            alive.insert(row.id);
        }
    }
    const bool changed = alive.size() != m_selected.size();
    m_selected = alive;
    m_hovered = -1;
    if (!keepTip) {
        updateRowTip(-1, 0);
    }
    updateScrollRange();
    viewport()->update();
    if (changed) {
        emit selectionChanged();
    }
}

QStringList SizeListView::selectedIds() const
{
    // En el orden de la lista, no en el del conjunto.
    QStringList ids;
    for (const SizeListRow &row : m_rows) {
        if (m_selected.contains(row.id)) {
            ids.append(row.id);
        }
    }
    return ids;
}

void SizeListView::setSelectedIds(const QStringList &ids)
{
    m_selected = QSet<QString>(ids.begin(), ids.end());
    viewport()->update();
    emit selectionChanged();
}

void SizeListView::clearSelection()
{
    if (m_selected.isEmpty()) {
        return;
    }
    m_selected.clear();
    viewport()->update();
    emit selectionChanged();
}

void SizeListView::setInteractive(bool interactive)
{
    m_interactive = interactive;
    if (!interactive) {
        setHoveredHeader(kNoColumn);
        setHovered(-1);
        updateRowTip(-1, 0);
    }
}

void SizeListView::setEmptyText(const QString &text)
{
    m_emptyText = text;
    viewport()->update();
}

void SizeListView::setTree(bool tree)
{
    m_tree = tree;
    viewport()->update();
}

void SizeListView::updateScrollRange()
{
    const int visible = qMax(0, viewport()->height() - kHeaderHeight);
    const int total = int(m_rows.size()) * kRowHeight;
    verticalScrollBar()->setPageStep(visible);
    verticalScrollBar()->setRange(0, qMax(0, total - visible));
}

void SizeListView::resizeEvent(QResizeEvent *event)
{
    QAbstractScrollArea::resizeEvent(event);
    updateScrollRange();
}

int SizeListView::rowAt(const QPoint &pos) const
{
    if (pos.y() < kHeaderHeight) {
        return -1;
    }
    const int row = (pos.y() - kHeaderHeight + verticalScrollBar()->value()) / kRowHeight;
    return row >= 0 && row < m_rows.size() ? row : -1;
}

int SizeListView::nameLeft(const SizeListRow &row) const
{
    return kPadX + row.depth * kIndent;
}

int SizeListView::columnsLeft() const
{
    int width = 0;
    for (const SizeListColumn &column : m_columns) {
        width += column.width + kColumnGap;
    }
    return viewport()->width() - kPadX - width;
}

QRect SizeListView::expanderRect(int row) const
{
    const int top = kHeaderHeight + row * kRowHeight - verticalScrollBar()->value();
    return QRect(nameLeft(m_rows.at(row)), top + (kRowHeight - 20) / 2, kExpander, 20);
}

void SizeListView::setHovered(int row)
{
    if (row == m_hovered) {
        return;
    }
    m_hovered = row;
    const bool hand = (row >= 0 && m_interactive && m_rows.at(row).selectable) || m_hoveredHeader != kNoColumn;
    viewport()->setCursor(hand ? Qt::PointingHandCursor : Qt::ArrowCursor);
    viewport()->update();
}

void SizeListView::setHoveredHeader(int column)
{
    if (column == m_hoveredHeader) {
        return;
    }
    m_hoveredHeader = column;
    const bool hand = column != kNoColumn || (m_hovered >= 0 && m_interactive && m_rows.at(m_hovered).selectable);
    viewport()->setCursor(hand ? Qt::PointingHandCursor : Qt::ArrowCursor);
    viewport()->update(QRect(0, 0, viewport()->width(), kHeaderHeight));
}

void SizeListView::updateRowTip(int row, int x)
{
    if (row == m_tipRow) {
        return;
    }
    m_tipRow = row;
    CustomTooltip::instance()->hideToolTip();
    if (row < 0 || row >= m_rows.size()) {
        m_tipAnchor->setGeometry(0, 0, 0, 0);
        return;
    }
    // Solo cuando agrega algo: la ruta entera de una fila que muestra nada mas que el nombre, o el
    // nombre entero cuando se pinta recortado.
    const SizeListRow &entry = m_rows.at(row);
    if (entry.tooltip.isEmpty() || (entry.tooltip == entry.name && !nameIsCut(entry))) {
        m_tipAnchor->setGeometry(0, 0, 0, 0);
        return;
    }
    const int top = kHeaderHeight + row * kRowHeight - verticalScrollBar()->value();
    m_tipAnchor->setGeometry(0, top, viewport()->width(), kRowHeight);
    CustomTooltip::instance()->requestToolTip(entry.tooltip.toHtmlEscaped(), m_tipAnchor,
                                              m_tipAnchor->mapToGlobal(QPoint(x, kRowHeight)));
}

bool SizeListView::nameIsCut(const SizeListRow &row) const
{
    // Las mismas cuentas que el pintado del nombre (paintEvent).
    int x = nameLeft(row);
    if (m_tree) {
        x += kExpander + kPartGap;
    }
    if (row.hasIcon) {
        x += kIcon + kPartGap;
    }
    const int available = columnsLeft() - x;
    if (available <= 8) {
        return true;
    }
    QFont noteFont = Theme::uiFont(12);
    noteFont.setItalic(true);
    const QFont chipFont = Theme::uiFont(11.5, QFont::Medium);
    const int extras = (row.note.isEmpty() ? 0 : textWidth(noteFont, row.note) + kPartGap)
                       + (row.chip.isEmpty() ? 0 : textWidth(chipFont, row.chip) + 14 + kPartGap);
    const int limit = qMax(8, row.detail.isEmpty() ? available - extras : int(available * 0.6));
    QFont nameFont = Theme::uiFont(13);
    nameFont.setItalic(row.muted);
    nameFont.setWeight(row.heading ? QFont::DemiBold : QFont::Normal);
    return textWidth(nameFont, row.prefix + row.name) > limit;
}

void SizeListView::mouseMoveEvent(QMouseEvent *event)
{
    const bool inHeader = event->pos().y() < kHeaderHeight;
    setHoveredHeader(m_interactive && inHeader ? headerColumnAt(event->pos().x()) : kNoColumn);
    const int row = m_interactive ? rowAt(event->pos()) : -1;
    setHovered(row);
    updateRowTip(row, event->pos().x());
}

void SizeListView::leaveEvent(QEvent *event)
{
    // Un Leave con el cursor todavia adentro (otra ventana que se le puso encima un instante) no cuenta,
    // salvo que el cursor este en la franja del borde que estira la ventana (platform/WindowFrame.h):
    // ahi Windows se lo lleva, y la fila no puede quedar resaltada ni con su tooltip.
    const QPoint inWindow = window()->mapFromGlobal(QCursor::pos());
    const int edge = WindowFrame::kResizeBorder + 1;
    const bool onEdge = inWindow.x() < edge || inWindow.y() < edge || inWindow.x() >= window()->width() - edge
                        || inWindow.y() >= window()->height() - edge;
    if (!onEdge && viewport()->rect().contains(viewport()->mapFromGlobal(QCursor::pos()))) {
        QAbstractScrollArea::leaveEvent(event);
        return;
    }
    setHoveredHeader(kNoColumn);
    setHovered(-1);
    updateRowTip(-1, 0);
    QAbstractScrollArea::leaveEvent(event);
}

void SizeListView::mousePressEvent(QMouseEvent *event)
{
    if (!m_interactive || event->button() != Qt::LeftButton) {
        return;
    }
    if (event->pos().y() < kHeaderHeight) {
        const int column = headerColumnAt(event->pos().x());
        if (column != kNoColumn) {
            emit sortRequested(column);
        }
        return;
    }
    const int index = rowAt(event->pos());
    if (index < 0) {
        return;
    }
    const SizeListRow &row = m_rows.at(index);
    if (row.expander != SizeListRow::Expander::None && expanderRect(index).adjusted(-3, -4, 3, 4).contains(event->pos())) {
        emit expanderClicked(row.id);
        return;
    }
    if (!row.selectable) {
        return;
    }
    if (m_selected.contains(row.id)) {
        m_selected.remove(row.id);
    } else {
        m_selected.insert(row.id);
    }
    viewport()->update();
    emit selectionChanged();
}

void SizeListView::mouseDoubleClickEvent(QMouseEvent *event)
{
    if (!m_interactive || event->button() != Qt::LeftButton) {
        return;
    }
    // Dos clicks rapidos en un titulo son dos cambios de sentido, no uno.
    if (event->pos().y() < kHeaderHeight) {
        mousePressEvent(event);
        return;
    }
    const int index = rowAt(event->pos());
    if (index < 0 || m_rows.at(index).muted) {
        return;
    }
    const SizeListRow &row = m_rows.at(index);
    // Dos clicks rapidos en la flecha la mueven dos veces: no "activan" la fila.
    if (row.expander != SizeListRow::Expander::None && expanderRect(index).adjusted(-3, -4, 3, 4).contains(event->pos())) {
        emit expanderClicked(row.id);
        return;
    }
    // El segundo click del doble click ya solto la fila que el primero habia elegido: se vuelve a elegir.
    if (row.selectable && !m_selected.contains(row.id)) {
        m_selected.insert(row.id);
        viewport()->update();
        emit selectionChanged();
    }
    emit activated(row.id);
}

void SizeListView::paintEvent(QPaintEvent *)
{
    QPainter painter(viewport());
    painter.setRenderHint(QPainter::Antialiasing, true);
    const int width = viewport()->width();
    const int height = viewport()->height();
    painter.fillRect(viewport()->rect(), Theme::color(Theme::kWindow));

    const QFont nameFont = Theme::uiFont(13);
    const QFont sizeFont = Theme::uiFont(13, QFont::Medium);
    const QFont headingFont = Theme::uiFont(13, QFont::DemiBold);
    const QFont dimFont = Theme::uiFont(12);
    QFont noteFont = dimFont;
    noteFont.setItalic(true);
    QFont mutedFont = nameFont;
    mutedFont.setItalic(true);
    const QFont chipFont = Theme::uiFont(11.5, QFont::Medium);

    const QColor text = Theme::color(Theme::kText);
    const QColor strong = Theme::color(Theme::kTextStrong);
    const QColor bright = Theme::color(Theme::kTextBright);
    const QColor faint = Theme::color(Theme::kTextFaint);
    const QColor iconColor = Theme::color(Theme::kIcon);

    // ---- Filas visibles.
    const int offset = verticalScrollBar()->value();
    const int first = qMax(0, offset / kRowHeight);
    const int last = qMin(int(m_rows.size()) - 1, (offset + height - kHeaderHeight) / kRowHeight);
    const int columnsStart = columnsLeft();
    for (int index = first; index <= last; ++index) {
        const SizeListRow &row = m_rows.at(index);
        const int top = kHeaderHeight + index * kRowHeight - offset;
        const QRect rowRect(0, top, width, kRowHeight);
        const bool selected = m_selected.contains(row.id);
        if (row.heading) {
            // El encabezado de un grupo: banda de tarjeta y una linea arriba que lo separa del grupo anterior.
            painter.fillRect(rowRect, Theme::color(Theme::kCard));
            if (index > 0) {
                painter.fillRect(QRect(0, top, width, 1), Theme::color(Theme::kDivider));
            }
        }
        if (selected) {
            painter.fillRect(rowRect, Theme::color(Theme::kListSelected));
        } else if (index == m_hovered && !row.muted) {
            painter.fillRect(rowRect, Theme::color(Theme::kListHover));
        }

        // -- Nombre: flecha, icono, texto, aclaracion, etiqueta, ruta.
        int x = nameLeft(row);
        const int nameRight = columnsStart;
        if (row.expander != SizeListRow::Expander::None) {
            const QRectF glyph(x + (kExpander - 10) / 2.0, top + (kRowHeight - 10) / 2.0, 10, 10);
            Icons::paint(painter, row.expander == SizeListRow::Expander::Open ? Icon::TreeOpen : Icon::TreeClosed, glyph, iconColor);
        }
        if (m_tree) {
            x += kExpander + kPartGap;
        }
        if (row.hasIcon) {
            const QRectF glyph(x, top + (kRowHeight - kIcon) / 2.0, kIcon, kIcon);
            Icons::paint(painter, row.icon, glyph, selected ? Theme::color(Theme::kLink) : iconColor);
            x += kIcon + kPartGap;
        }
        int available = nameRight - x;
        if (available > 8) {
            painter.setFont(row.muted ? mutedFont : (row.heading ? headingFont : nameFont));
            const QColor namePen = row.muted ? faint : (selected || row.heading ? bright : text);
            // Con una ruta al lado, el nombre toma lo suyo (hasta el 60 %) y la ruta el resto.
            const int extras = (row.note.isEmpty() ? 0 : textWidth(noteFont, row.note) + kPartGap)
                               + (row.chip.isEmpty() ? 0 : textWidth(chipFont, row.chip) + 14 + kPartGap);
            const int fullWidth = textWidth(painter.font(), row.name);
            int nameLimit = row.detail.isEmpty() ? available - extras : int(available * 0.6);
            if (!row.prefix.isEmpty()) {
                // La carpeta va antes, en gris, y es lo primero que se recorta (por la izquierda): el nombre se
                // lee entero mientras entre.
                const int prefixWidth = qMin(textWidth(painter.font(), row.prefix), nameLimit - qMin(fullWidth, nameLimit));
                if (prefixWidth > 8) {
                    painter.setPen(faint);
                    painter.drawText(QRect(x, top, prefixWidth, kRowHeight), Qt::AlignRight | Qt::AlignVCenter,
                                     QFontMetricsF(painter.font()).elidedText(row.prefix, Qt::ElideLeft, prefixWidth));
                    x += prefixWidth;
                    nameLimit -= prefixWidth;
                }
            }
            painter.setPen(namePen);
            const int nameWidth = qMin(fullWidth, qMax(8, nameLimit));
            // Se recorta solo si de verdad no entra.
            painter.drawText(QRect(x, top, nameWidth, kRowHeight), Qt::AlignLeft | Qt::AlignVCenter,
                             fullWidth <= nameWidth ? row.name
                                                    : QFontMetricsF(painter.font()).elidedText(row.name, Qt::ElideRight, nameWidth));
            x += nameWidth + kPartGap;
            if (!row.note.isEmpty() && x < nameRight) {
                painter.setFont(noteFont);
                painter.setPen(faint);
                const int noteWidth = qMin(QFontMetrics(noteFont).horizontalAdvance(row.note), nameRight - x);
                painter.drawText(QRect(x, top, noteWidth, kRowHeight), Qt::AlignLeft | Qt::AlignVCenter, row.note);
                x += noteWidth + kPartGap;
            }
            if (!row.chip.isEmpty() && x < nameRight) {
                // `.chip.src`: fondo transparente, borde #333, 18 de alto.
                painter.setFont(chipFont);
                const int chipWidth = QFontMetrics(chipFont).horizontalAdvance(row.chip) + 14;
                const QRectF chipRect(x + 0.5, top + (kRowHeight - 18) / 2.0 + 0.5, chipWidth - 1, 17);
                painter.setPen(QPen(Theme::color("#333333"), 1)); // el borde de `chip[tone="src"]`
                painter.setBrush(Qt::NoBrush);
                painter.drawRoundedRect(chipRect, 4, 4);
                painter.setPen(Theme::color(Theme::kTextMuted));
                painter.drawText(chipRect, Qt::AlignCenter, row.chip);
                x += chipWidth + kPartGap;
            }
            // La ruta va a 10 del nombre (`.lrow .pth`), no a 6 como las demas piezas.
            x += row.detail.isEmpty() ? 0 : 4;
            available = nameRight - x;
            if (!row.detail.isEmpty() && available > 30) {
                painter.setFont(dimFont);
                painter.setPen(faint);
                painter.drawText(QRect(x, top, available, kRowHeight), Qt::AlignLeft | Qt::AlignVCenter,
                                 QFontMetrics(dimFont).elidedText(row.detail, Qt::ElideLeft, available));
            }
        }

        // -- Columnas.
        int columnX = columnsStart + kColumnGap;
        for (int c = 0; c < m_columns.size(); ++c) {
            const SizeListColumn &column = m_columns.at(c);
            const QRect cell(columnX, top, column.width, kRowHeight);
            const QString value = row.cells.value(c);
            switch (column.kind) {
            case SizeListColumn::Kind::Size: {
                painter.setFont(row.muted ? mutedFont : (row.heading ? headingFont : sizeFont));
                QColor color = row.muted ? faint : strong;
                if (row.tone == 1) {
                    color = Theme::color(Theme::kWarn);
                } else if (row.tone == 2) {
                    color = Theme::color(Theme::kOk);
                }
                painter.setPen(color);
                painter.drawText(cell, Qt::AlignRight | Qt::AlignVCenter, value);
                break;
            }
            case SizeListColumn::Kind::Share: {
                if (row.share >= 0.0) {
                    const QRectF rail(cell.left(), top + (kRowHeight - 4) / 2.0, cell.width() - kShareText - 8, 4);
                    painter.setPen(Qt::NoPen);
                    painter.setBrush(Theme::color(Theme::kTile));
                    painter.drawRoundedRect(rail, 2, 2);
                    QRectF fill = rail;
                    fill.setWidth(qMax(2.0, rail.width() * qBound(0.0, row.share, 1.0)));
                    painter.setBrush(Theme::color(selected ? Theme::kAccent : Theme::kBarFill));
                    painter.drawRoundedRect(fill, 2, 2);
                    painter.setFont(dimFont);
                    painter.setPen(faint);
                    painter.drawText(cell, Qt::AlignRight | Qt::AlignVCenter, value);
                }
                break;
            }
            case SizeListColumn::Kind::Text:
                painter.setFont(dimFont);
                painter.setPen(faint);
                painter.drawText(cell, Qt::AlignRight | Qt::AlignVCenter, value);
                break;
            }
            columnX += column.width + kColumnGap;
        }
    }

    if (m_rows.isEmpty() && !m_emptyText.isEmpty()) {
        painter.setFont(Theme::uiFont(13));
        painter.setPen(faint);
        painter.drawText(QRect(kPadX, kHeaderHeight, width - 2 * kPadX, height - kHeaderHeight), Qt::AlignCenter | Qt::TextWordWrap,
                         m_emptyText);
    }

    // ---- Encabezado, fijo arriba (se pinta al final para tapar la fila que pasa por debajo).
    painter.fillRect(QRect(0, 0, width, kHeaderHeight), Theme::color(Theme::kWindow));
    painter.fillRect(QRect(0, kHeaderHeight - 1, width, 1), Theme::color(Theme::kDivider));
    // El titulo de la columna ordenada va en texto fuerte con su flecha; el que tiene el mouse, igual de
    // fuerte (se puede ordenar por cualquiera).
    painter.setFont(headerFont());
    const auto headerPen = [&](int column) {
        return column == m_sortColumn || column == m_hoveredHeader ? strong : faint;
    };
    painter.setPen(headerPen(kNameColumn));
    painter.drawText(QRect(kPadX, 0, columnsStart - kPadX, kHeaderHeight - 1), Qt::AlignLeft | Qt::AlignVCenter,
                     headerTitle(m_nameTitle, kNameColumn));
    int columnX = columnsStart + kColumnGap;
    for (int c = 0; c < m_columns.size(); ++c) {
        const SizeListColumn &column = m_columns.at(c);
        painter.setPen(headerPen(c));
        painter.drawText(QRect(columnX, 0, column.width, kHeaderHeight - 1), Qt::AlignRight | Qt::AlignVCenter,
                         headerTitle(column.title, c));
        columnX += column.width + kColumnGap;
    }
}

// ------------------------------------------------------------------ ChangeShareBar

namespace {

// `.summary` del canvas: 8 arriba, barra de 10 con 2 entre partes, 8 hasta la leyenda, 18 entre items.
constexpr int kShareTop = 8;
constexpr int kShareBar = 10;
constexpr int kShareGap = 2;
constexpr int kLegendTop = 8;
constexpr int kLegendLine = 18;
constexpr int kLegendGap = 18;
constexpr int kSwatch = 10;

} // namespace

ChangeShareBar::ChangeShareBar(QWidget *parent)
    : QWidget(parent)
{
    setAttribute(Qt::WA_TransparentForMouseEvents);
    setFocusPolicy(Qt::NoFocus);
    setFixedHeight(kShareTop + kShareBar + kLegendTop + kLegendLine + 6);
    hide();
}

void ChangeShareBar::setParts(const QList<Part> &parts)
{
    m_parts.clear();
    for (const Part &part : parts) {
        if (part.bytes > 0) {
            m_parts.append(part);
        }
    }
    setVisible(!m_parts.isEmpty());
    update();
}

void ChangeShareBar::paintEvent(QPaintEvent *)
{
    QPainter painter(this);
    painter.setRenderHint(QPainter::Antialiasing, true);
    painter.fillRect(rect(), Theme::color(Theme::kWindow));
    qint64 total = 0;
    for (const Part &part : m_parts) {
        total += part.bytes;
    }
    if (total <= 0) {
        return;
    }

    // -- La barra: cada parte a escala, con un hueco fijo entre partes que se descuenta del ancho.
    const int left = kPadX;
    const int barWidth = width() - 2 * kPadX;
    const double usable = barWidth - kShareGap * double(m_parts.size() - 1);
    double x = left;
    painter.setPen(Qt::NoPen);
    for (const Part &part : m_parts) {
        const double partWidth = qMax(2.0, usable * double(part.bytes) / double(total));
        painter.setBrush(part.color);
        painter.drawRoundedRect(QRectF(x, kShareTop, partWidth, kShareBar), 2, 2);
        x += partWidth + kShareGap;
    }

    // -- La leyenda, en una sola linea: lo que no entra no se nombra.
    const QFont labelFont = Theme::uiFont(12);
    const QFont valueFont = Theme::uiFont(12, QFont::DemiBold);
    const int top = kShareTop + kShareBar + kLegendTop;
    int legendX = left;
    for (const Part &part : m_parts) {
        const QString value = QStringLiteral("+") + DiskSpace::formatSize(part.bytes);
        // Una ruta larga se recorta por el medio: se leen el principio y la carpeta.
        const QString label = QFontMetricsF(labelFont).elidedText(part.label, Qt::ElideMiddle, 260);
        const int labelWidth = textWidth(labelFont, label);
        const int valueWidth = textWidth(valueFont, value);
        const int itemWidth = kSwatch + kPartGap + labelWidth + 5 + valueWidth;
        if (legendX + itemWidth > left + barWidth) {
            break;
        }
        painter.setPen(Qt::NoPen);
        painter.setBrush(part.color);
        painter.drawRoundedRect(QRectF(legendX, top + (kLegendLine - kSwatch) / 2.0, kSwatch, kSwatch), 2, 2);
        legendX += kSwatch + kPartGap;
        painter.setFont(labelFont);
        painter.setPen(Theme::color(Theme::kTextMuted));
        painter.drawText(QRect(legendX, top, labelWidth, kLegendLine), Qt::AlignLeft | Qt::AlignVCenter, label);
        legendX += labelWidth + 5;
        painter.setFont(valueFont);
        painter.setPen(Theme::color(Theme::kTextStrong));
        painter.drawText(QRect(legendX, top, valueWidth, kLegendLine), Qt::AlignLeft | Qt::AlignVCenter, value);
        legendX += valueWidth + kLegendGap;
    }
}
