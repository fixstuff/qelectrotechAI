/*
	Copyright 2006-2026 The QElectroTech Team
	This file is part of QElectroTech.

	QElectroTech is free software: you can redistribute it and/or modify
	it under the terms of the GNU General Public License as published by
	the Free Software Foundation, either version 2 of the License, or
	(at your option) any later version.

	QElectroTech is distributed in the hope that it will be useful,
	but WITHOUT ANY WARRANTY; without even the implied warranty of
	MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
	GNU General Public License for more details.

	You should have received a copy of the GNU General Public License
	along with QElectroTech.  If not, see <http://www.gnu.org/licenses/>.
*/
#include "aicommands.h"

#include "../ElementsCollection/elementslocation.h"
#include "../QPropertyUndoCommand/qpropertyundocommand.h"
#include "../autoNum/symbolrenumber.h"
#include "../cli_export.h"
#include "../autoNum/wirerenumber.h"
#include "../conductorautonumerotation.h"
#include "../conductorprofile.h"
#include "../conductorproperties.h"
#include "../dataBase/projectdatabase.h"
#include "../dataBase/ui/elementquerywidget.h"
#include "../dataBase/ui/summaryquerywidget.h"
#include "../diagram.h"
#include "../diagramcommands.h"
#include "../diagramcontent.h"
#include "../diagramcontext.h"
#include "../diagramposition.h"
#include "../diagramview.h"
#include "../exportproperties.h"
#include "../factory/elementfactory.h"
#include "../projectview.h"
#include "../qetapp.h"
#include "../qetdiagrameditor.h"
#include "../qetgraphicsitem/ViewItem/projectdbmodel.h"
#include "../qetgraphicsitem/ViewItem/qetgraphicstableitem.h"
#include "../qetgraphicsitem/conductor.h"
#include "../qetgraphicsitem/conductortextitem.h"
#include "../qetgraphicsitem/diagramimageitem.h"
#include "../qetgraphicsitem/dynamicelementtextitem.h"
#include "../qetgraphicsitem/element.h"
#include "../qetgraphicsitem/independenttextitem.h"
#include "../qetgraphicsitem/qetshapeitem.h"
#include "../qetgraphicsitem/terminal.h"
#include "../qetproject.h"
#include "../qetresult.h"
#include "../titleblockproperties.h"
#include "../undocommand/addelementtextcommand.h"
#include "../undocommand/addgraphicsobjectcommand.h"
#include "../undocommand/changeelementinformationcommand.h"
#include "../undocommand/deleteqgraphicsitemcommand.h"
#include "../undocommand/linkelementcommand.h"
#include "../undocommand/movegraphicsitemcommand.h"
#include <algorithm>
#include "../utils/qetutils.h"

#include <QBuffer>
#include <QDate>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QHash>
#include <QUuid>
#include <QImage>
#include <QJsonArray>
#include <QJsonDocument>
#include <QPixmap>
#include <QSet>
#include <QSettings>
#include <QSqlError>
#include <QSqlQuery>
#include <QSqlRecord>

namespace {

/**
	@return every project open in the running instance, in the order the
	editors and their sub windows report them. An AI client addresses a
	project by its index in this list.
*/
QList<QETProject *> openedProjects()
{
	QList<QETProject *> projects;
	for (QETDiagramEditor *editor : QETApp::diagramEditors())
	{
		for (ProjectView *project_view : editor->openedProjects())
		{
			if (project_view->project()
					&& !projects.contains(project_view->project())) {
				projects << project_view->project();
			}
		}
	}
	return projects;
}

/**
	@return the diagram editor to issue window-level commands to, or nullptr
	when the instance has none open.
*/
QETDiagramEditor *firstEditor()
{
	const auto editors = QETApp::diagramEditors();
	return editors.isEmpty() ? nullptr : editors.first();
}

/**
	Show or hide a conductor's text.
	A wire number QElectroTech is told not to draw is not a wire label, so an
	AI numbering pass has to be able to turn the text on.
*/
void setConductorTextVisible(Conductor *conductor, bool visible)
{
	if (!conductor || !conductor->diagram()
			|| conductor->properties().m_show_text == visible) {
		return;
	}

	ConductorProperties properties = conductor->properties();
	properties.m_show_text = visible;

	QVariant old_value, new_value;
	old_value.setValue(conductor->properties());
	new_value.setValue(properties);
	auto *undo = new QPropertyUndoCommand(
				conductor, "properties", old_value, new_value);
	undo->setText(QObject::tr("Display the wire text", "undo caption"));
	conductor->diagram()->undoStack().push(undo);
}

/**
	Read an optional string field.
*/
bool takeString(const QJsonObject &command, const QString &key, QString &out)
{
	if (!command.contains(key)) {
		return false;
	}
	out = command.value(key).toString();
	return true;
}

/**
	The independent texts of a sheet, top-to-bottom then left-to-right, so
	the index list_texts reports is stable between calls.
*/
QList<IndependentTextItem *> sheetTexts(Diagram *diagram)
{
	QList<IndependentTextItem *> texts;
	for (QGraphicsItem *item : diagram->items()) {
		if (item->type() == IndependentTextItem::Type) {
			texts << static_cast<IndependentTextItem *>(item);
		}
	}
	std::sort(texts.begin(), texts.end(),
		  [](IndependentTextItem *a, IndependentTextItem *b) {
			  if (a->pos().y() != b->pos().y()) {
				  return a->pos().y() < b->pos().y();
			  }
			  return a->pos().x() < b->pos().x();
		  });
	return texts;
}

QJsonObject textToJson(IndependentTextItem *item, int index)
{
	QJsonObject object;
	const QRectF rect = item->sceneBoundingRect();
	object[QStringLiteral("index")] = index;
	object[QStringLiteral("text")] = item->toPlainText();
	object[QStringLiteral("x")] = item->pos().x();
	object[QStringLiteral("y")] = item->pos().y();
	object[QStringLiteral("width")] = rect.width();
	object[QStringLiteral("height")] = rect.height();
	object[QStringLiteral("rotation")] = item->rotation();
	return object;
}

QList<QetGraphicsTableItem *> sheetTables(Diagram *diagram)
{
	QList<QetGraphicsTableItem *> tables;
	for (QGraphicsItem *item : diagram->items()) {
		if (item->type() == QetGraphicsTableItem::Type) {
			tables << static_cast<QetGraphicsTableItem *>(item);
		}
	}
	std::sort(tables.begin(), tables.end(),
		  [](QetGraphicsTableItem *a, QetGraphicsTableItem *b) {
			  if (a->pos().y() != b->pos().y()) {
				  return a->pos().y() < b->pos().y();
			  }
			  return a->pos().x() < b->pos().x();
		  });
	return tables;
}

QJsonObject tableToJson(QetGraphicsTableItem *table)
{
	QJsonObject object;
	const QRectF rect = table->sceneBoundingRect();
	object[QStringLiteral("uuid")] = table->uuid().toString();
	object[QStringLiteral("name")] = table->tableName();
	object[QStringLiteral("x")] = table->pos().x();
	object[QStringLiteral("y")] = table->pos().y();
	object[QStringLiteral("width")] = rect.width();
	object[QStringLiteral("height")] = rect.height();
	return object;
}

/**
	The pictures placed on a sheet, top-to-bottom then left-to-right, so the
	index list_images reports is stable between calls. Images carry no uuid,
	so the index is how move_image and delete_images address them — the same
	bargain as the independent texts.
*/
QList<DiagramImageItem *> sheetImages(Diagram *diagram)
{
	QList<DiagramImageItem *> images;
	for (QGraphicsItem *item : diagram->items()) {
		if (item->type() == DiagramImageItem::Type) {
			images << static_cast<DiagramImageItem *>(item);
		}
	}
	std::sort(images.begin(), images.end(),
		  [](DiagramImageItem *a, DiagramImageItem *b) {
			  if (a->pos().y() != b->pos().y()) {
				  return a->pos().y() < b->pos().y();
			  }
			  return a->pos().x() < b->pos().x();
		  });
	return images;
}

/**
	A placed picture. x/y/width/height are ONE box: the top-left corner and
	size the picture really covers on the sheet, scale and rotation applied.
	They are deliberately not the item's own pos — a picture scales about its
	centre, so its pos is somewhere off the drawn corner and reporting the
	two together made layouts land wrong. The pos is still reported, as
	origin_x/origin_y, for anything that needs the item itself.
	pixel_width and pixel_height are the stored image — what the project
	file carries.
*/
QJsonObject imageToJson(DiagramImageItem *image, int index)
{
	QJsonObject object;
	const QRectF drawn = image->sceneBoundingRect();
	object[QStringLiteral("index")] = index;
	object[QStringLiteral("x")] = drawn.x();
	object[QStringLiteral("y")] = drawn.y();
	object[QStringLiteral("origin_x")] = image->pos().x();
	object[QStringLiteral("origin_y")] = image->pos().y();
	object[QStringLiteral("width")] = drawn.width();
	object[QStringLiteral("height")] = drawn.height();
	object[QStringLiteral("scale")] = image->scale();
	object[QStringLiteral("rotation")] = image->rotation();
	object[QStringLiteral("z")] = image->zValue();
	object[QStringLiteral("pixel_width")] = image->boundingRect().width();
	object[QStringLiteral("pixel_height")] = image->boundingRect().height();
	return object;
}

	//The drawn shapes of a sheet, in the same y-then-x order as the texts
	//and pictures, so their index is stable between calls.
QList<QetShapeItem *> sheetShapes(Diagram *diagram)
{
	QList<QetShapeItem *> shapes;
	for (QGraphicsItem *item : diagram->items()) {
		if (item->type() == QetShapeItem::Type) {
			shapes << static_cast<QetShapeItem *>(item);
		}
	}
	std::sort(shapes.begin(), shapes.end(),
		  [](QetShapeItem *a, QetShapeItem *b) {
			  const QPointF pa = a->sceneBoundingRect().topLeft();
			  const QPointF pb = b->sceneBoundingRect().topLeft();
			  if (pa.y() != pb.y()) {
				  return pa.y() < pb.y();
			  }
			  return pa.x() < pb.x();
		  });
	return shapes;
}

const QHash<QString, Qt::PenStyle> &penStyles()
{
	static const QHash<QString, Qt::PenStyle> styles = {
		{QStringLiteral("solid"),        Qt::SolidLine},
		{QStringLiteral("dashed"),       Qt::DashLine},
		{QStringLiteral("dotted"),       Qt::DotLine},
		{QStringLiteral("dash_dot"),     Qt::DashDotLine},
		{QStringLiteral("dash_dot_dot"), Qt::DashDotDotLine},
		{QStringLiteral("none"),         Qt::NoPen}
	};
	return styles;
}

QString penStyleName(Qt::PenStyle style)
{
	for (auto it = penStyles().constBegin() ; it != penStyles().constEnd() ; ++it)
	{
		if (it.value() == style) {
			return it.key();
		}
	}
	return QStringLiteral("solid");
}

QString shapeKindName(QetShapeItem::ShapeType type)
{
	switch (type)
	{
		case QetShapeItem::Line:      return QStringLiteral("line");
		case QetShapeItem::Rectangle: return QStringLiteral("rectangle");
		case QetShapeItem::Ellipse:   return QStringLiteral("ellipse");
		case QetShapeItem::Polygon:   return QStringLiteral("polygon");
	}
	return QStringLiteral("line");
}

/**
	A drawn shape: its kind, the geometry in the form that kind is given in,
	its pen and fill, and the box it covers on the sheet.
*/
QJsonObject shapeToJson(QetShapeItem *shape, int index)
{
	QJsonObject object;
	object[QStringLiteral("index")] = index;
	object[QStringLiteral("kind")] = shapeKindName(shape->shapeType());

	if (shape->shapeType() == QetShapeItem::Line)
	{
		const QLineF line = shape->line();
		object[QStringLiteral("x1")] = line.x1();
		object[QStringLiteral("y1")] = line.y1();
		object[QStringLiteral("x2")] = line.x2();
		object[QStringLiteral("y2")] = line.y2();
	}
	else if (shape->shapeType() == QetShapeItem::Polygon)
	{
		QJsonArray points;
		for (const QPointF &point : shape->polygon())
		{
			QJsonObject entry;
			entry[QStringLiteral("x")] = point.x();
			entry[QStringLiteral("y")] = point.y();
			points << entry;
		}
		object[QStringLiteral("points")] = points;
		object[QStringLiteral("closed")] = shape->isClosed();
	}
	else
	{
		const QRectF rect = shape->rect();
		object[QStringLiteral("x")] = rect.x();
		object[QStringLiteral("y")] = rect.y();
		object[QStringLiteral("width")] = rect.width();
		object[QStringLiteral("height")] = rect.height();
		if (shape->shapeType() == QetShapeItem::Rectangle)
		{
			object[QStringLiteral("x_radius")] = shape->XRadius();
			object[QStringLiteral("y_radius")] = shape->YRadius();
		}
	}

	const QPen pen = shape->pen();
	object[QStringLiteral("style")] = penStyleName(pen.style());
	object[QStringLiteral("line_weight")] = pen.widthF();
	object[QStringLiteral("color")] = pen.color().name();
	object[QStringLiteral("fill")] = shape->brush().style() == Qt::NoBrush
			? QStringLiteral("none") : shape->brush().color().name();
	object[QStringLiteral("z")] = shape->zValue();

	const QRectF box = shape->sceneBoundingRect();
	QJsonObject rect_object;
	rect_object[QStringLiteral("x")] = box.x();
	rect_object[QStringLiteral("y")] = box.y();
	rect_object[QStringLiteral("width")] = box.width();
	rect_object[QStringLiteral("height")] = box.height();
	object[QStringLiteral("bounding_rect")] = rect_object;
	return object;
}

/**
	Read the pen and fill fields shared by add_shape and set_shape onto a
	shape. Returns false and fills error when a name is not one we serve.
*/
bool applyShapeStyle(QetShapeItem *shape, const QJsonObject &command,
		     QPen &pen, QBrush &brush, QString &error)
{
	pen = shape->pen();
	brush = shape->brush();

	if (command.contains(QStringLiteral("style")))
	{
		const QString name = command.value(QStringLiteral("style")).toString();
		if (!penStyles().contains(name))
		{
			error = QStringLiteral("style must be one of solid, dashed, dotted, "
					       "dash_dot, dash_dot_dot, none — not ") + name;
			return false;
		}
		pen.setStyle(penStyles().value(name));
	}
	if (command.contains(QStringLiteral("line_weight"))) {
		pen.setWidthF(command.value(QStringLiteral("line_weight")).toDouble(1.0));
	}
	if (command.contains(QStringLiteral("color")))
	{
		const QColor color(command.value(QStringLiteral("color")).toString());
		if (!color.isValid())
		{
			error = QStringLiteral("color is not a colour QElectroTech understands: ")
					+ command.value(QStringLiteral("color")).toString();
			return false;
		}
		pen.setColor(color);
	}
	if (command.contains(QStringLiteral("fill")))
	{
		const QString name = command.value(QStringLiteral("fill")).toString();
		if (name.isEmpty() || name == QLatin1String("none")) {
			brush.setStyle(Qt::NoBrush);
		}
		else
		{
			const QColor color(name);
			if (!color.isValid())
			{
				error = QStringLiteral("fill must be a colour or \"none\", not ") + name;
				return false;
			}
			brush.setStyle(Qt::SolidPattern);
			brush.setColor(color);
		}
	}
	return true;
}

/**
	Does a wire segment touch a symbol's footprint? Endpoints inside count,
	so a segment that begins and ends within the rectangle is caught as well
	as one that crosses an edge.
*/
bool segmentCrossesRect(const QLineF &segment, const QRectF &rect)
{
	if (rect.contains(segment.p1()) || rect.contains(segment.p2())) {
		return true;
	}
	const QLineF edges[4] = {
		QLineF(rect.topLeft(), rect.topRight()),
		QLineF(rect.topRight(), rect.bottomRight()),
		QLineF(rect.bottomRight(), rect.bottomLeft()),
		QLineF(rect.bottomLeft(), rect.topLeft())
	};
	QPointF crossing;
	for (const QLineF &edge : edges)
	{
		if (segment.intersects(edge, &crossing) == QLineF::BoundedIntersection) {
			return true;
		}
	}
	return false;
}

	//How a finding names a symbol: its tag when it has one, else the symbol
	//kind, so "wire runs over K3" rather than a uuid.
QString symbolName(Element *element)
{
	const QString label = element->actualLabel();
	return label.isEmpty() ? element->name() : label;
}

QString wireName(Conductor *conductor)
{
	const QString text = conductor->properties().text;
	if (!text.trimmed().isEmpty()) {
		return text;
	}
	Element *first = conductor->terminal1
			? conductor->terminal1->parentElement() : nullptr;
	Element *second = conductor->terminal2
			? conductor->terminal2->parentElement() : nullptr;
	if (first && second)
	{
		return QStringLiteral("%1→%2").arg(symbolName(first), symbolName(second));
	}
	return QStringLiteral("(unnamed)");
}

	//A potential name as the hookup rule compares them. A library writes the
	//same rail as "+24V", "24 V" or "24VDC" depending on who drew the symbol,
	//and none of those is a different potential.
QString normalizedPotential(const QString &raw)
{
	QString name = raw.trimmed().toUpper();
	name.remove(QLatin1Char(' '));
	while (name.startsWith(QLatin1Char('+'))) {
		name.remove(0, 1);
	}
	if (name.endsWith(QLatin1String("DC")) && name.size() > 2) {
		name.chop(2);
	}
	return name;
}

	//A terminal strip named for what it carries — TB24, TB0V, TBPE — is that
	//potential at every position, though no position is NAMED for one. The
	//strip's tag is where the potential is written, so read it there. A tag
	//that is bare digits means volts: TB24 is the 24V strip. That expansion
	//happens HERE and not in the potential vocabulary, because a bare "24"
	//in the vocabulary would match contact 24 of a relay's 23-24 pair — it
	//did, on PSR1, the first time this check ran.
QString potentialOfSymbol(const QString &label)
{
	QString name = label.trimmed().toUpper();
	if (name.startsWith(QLatin1String("TB"))) {
		name.remove(0, 2);
	}
	while (name.startsWith(QLatin1Char('-')) || name.startsWith(QLatin1Char('_'))) {
		name.remove(0, 1);
	}
	name = normalizedPotential(name);
	bool digits = !name.isEmpty();
	for (const QChar &character : name)
	{
		if (!character.isDigit()) {
			digits = false;
			break;
		}
	}
	return digits ? name + QLatin1Char('V') : name;
}

	//A sheet-reference arrow: QET's own folio referencing elements, the
	//"next folio" and "previous folio" pair.
bool isReportArrow(Element *element)
{
	return element && (element->linkType() & Element::AllReport);
}

	//The far end of a wire, seen from one of its terminals.
Terminal *otherEnd(Conductor *conductor, Terminal *terminal)
{
	if (!conductor) {
		return nullptr;
	}
	return conductor->terminal1 == terminal
			? conductor->terminal2 : conductor->terminal1;
}

	//Every point of a wire's route, in scene coordinates.
QList<QPointF> conductorPoints(Conductor *conductor)
{
	QList<QPointF> points;
	for (const QPolygonF &polygon : conductor->path().toSubpathPolygons())
	{
		for (const QPointF &point : polygon) {
			points << conductor->mapToScene(point);
		}
	}
	return points;
}

qreal conductorLength(Conductor *conductor)
{
	const QList<QPointF> points = conductorPoints(conductor);
	qreal length = 0;
	for (int i = 1 ; i < points.size() ; ++i) {
		length += QLineF(points.at(i - 1), points.at(i)).length();
	}
	return length;
}

	//The stub the rule asks for is ONE straight line on the pin's own row.
	//A corner in it means the feed came from somewhere else and was bent to
	//arrive — which is the thing the rule exists to stop.
bool isStraightRun(Conductor *conductor)
{
	const QList<QPointF> points = conductorPoints(conductor);
	if (points.size() < 2) {
		return false;
	}
	bool same_x = true;
	bool same_y = true;
	for (const QPointF &point : points)
	{
		if (qAbs(point.x() - points.first().x()) > 0.5) {
			same_x = false;
		}
		if (qAbs(point.y() - points.first().y()) > 0.5) {
			same_y = false;
		}
	}
	return same_x || same_y;
}

	//One text on a sheet, with what owns it, for the collision checks.
struct TextBox
{
	QRectF rect;
	QString owner;
	Element *owner_element;
};

/**
	Encode an image as the png_base64 field of a result. McpProtocol turns
	that field into an image content block, so the client sees the picture.
*/
template <class Paintable>
void putPngBase64(const Paintable &image, QJsonObject &result)
{
	QByteArray bytes;
	QBuffer buffer(&bytes);
	buffer.open(QIODevice::WriteOnly);
	image.save(&buffer, "PNG");
	result[QStringLiteral("png_base64")] = QString::fromLatin1(bytes.toBase64());
	result[QStringLiteral("mime")] = QStringLiteral("image/png");
}

/**
	Move one item to target as one undo step. MoveGraphicsItemCommand is
	built for a drag: by the time the editor pushes it the items are
	already where the user dropped them, so its first redo only records
	the movement for undo and moves nothing. Pushed on its own it leaves
	the item where it was - set_text and move_table both did exactly that.
	So the item is moved here first, then the command records it.
*/
void moveWithUndo(Diagram *diagram, const DiagramContent &content,
		  QGraphicsItem *item, const QPointF &target)
{
	const QPointF movement = target - item->pos();
	item->setPos(target);
	diagram->undoStack().push(new MoveGraphicsItemCommand(diagram, content, movement));
}

/**
	The view (and, through editor, the window) showing project, or nullptr.
	Sheet removal and reordering go through the view, not the project, so
	the tabs and the project's sheet list never disagree.
*/
ProjectView *projectViewFor(QETProject *project, QETDiagramEditor **editor = nullptr)
{
	for (QETDiagramEditor *candidate : QETApp::diagramEditors())
	{
		for (ProjectView *view : candidate->openedProjects())
		{
			if (view->project() == project)
			{
				if (editor) {
					*editor = candidate;
				}
				return view;
			}
		}
	}
	return nullptr;
}

/**
	The channel's vocabulary moved from QET's French-derived words (folio,
	element, conductor, nomenclature) to sheet, symbol, wire, bom on
	2026-09-07. Old tool names and field names keep working: this maps them
	onto the new ones before dispatch, so a client or script written against
	the old names is not broken. New code uses the new names.
*/
const QHash<QString, QString> &legacyActions()
{
	static const QHash<QString, QString> actions = {
		{QStringLiteral("add_folio"),          QStringLiteral("add_sheet")},
		{QStringLiteral("set_folio"),          QStringLiteral("set_sheet")},
		{QStringLiteral("list_folios"),        QStringLiteral("list_sheets")},
		{QStringLiteral("render_folio"),       QStringLiteral("render_sheet")},
		{QStringLiteral("add_element"),        QStringLiteral("add_symbol")},
		{QStringLiteral("move_element"),       QStringLiteral("move_symbol")},
		{QStringLiteral("set_element_info"),   QStringLiteral("set_symbol_info")},
		{QStringLiteral("link_elements"),      QStringLiteral("link_symbols")},
		{QStringLiteral("move_element_text"),  QStringLiteral("move_symbol_text")},
		{QStringLiteral("list_elements"),      QStringLiteral("list_symbols")},
		{QStringLiteral("add_conductor"),      QStringLiteral("add_wire")},
		{QStringLiteral("list_conductors"),    QStringLiteral("list_wires")},
		{QStringLiteral("set_conductor"),      QStringLiteral("set_wire")},
		{QStringLiteral("autonum_conductors"), QStringLiteral("autonum_wires")},
	};
	return actions;
}

QJsonObject modernize(const QJsonObject &command_in)
{
	const QHash<QString, QString> &actions = legacyActions();
	static const QHash<QString, QString> keys = {
		{QStringLiteral("folio"),           QStringLiteral("sheet")},
		{QStringLiteral("folio_label"),     QStringLiteral("sheet_label")},
		{QStringLiteral("adjust_to_folio"), QStringLiteral("adjust_to_sheet")},
	};

	QJsonObject command = command_in;
	const QString action = command.value(QStringLiteral("action")).toString();
	if (actions.contains(action)) {
		command[QStringLiteral("action")] = actions.value(action);
	}
	for (auto it = keys.constBegin() ; it != keys.constEnd() ; ++it)
	{
		if (command.contains(it.key()) && !command.contains(it.value())) {
			command[it.value()] = command.take(it.key());
		}
	}
	for (const QString &end_key : {QStringLiteral("from"), QStringLiteral("to")})
	{
		QJsonObject end = command.value(end_key).toObject();
		if (end.contains(QStringLiteral("element"))
				&& !end.contains(QStringLiteral("symbol")))
		{
			end[QStringLiteral("symbol")] = end.take(QStringLiteral("element"));
			command[end_key] = end;
		}
	}
	if (command.value(QStringLiteral("kind")).toString() == QLatin1String("nomenclature")) {
		command[QStringLiteral("kind")] = QStringLiteral("bom");
	}
	return command;
}

}

/**
	@brief AiCommands::execute
	Dispatch one AI command.
	@param command : the parsed JSON object
	@param result : filled with the action's payload when it succeeds
	@param error : filled with the reason when it does not
	@return true on success
*/
bool AiCommands::execute(const QJsonObject &command_in,
			 QJsonObject &result,
			 QString &error)
{
	const QJsonObject command = modernize(command_in);
	const QString action = command.value(QStringLiteral("action")).toString();

	if (action.isEmpty())
	{
		error = QStringLiteral("no action given");
		return false;
	}

		//Self description, so a client can discover the command set
		//without shipping its own copy of it.
	if (action == QStringLiteral("capabilities"))
	{
		result[QStringLiteral("actions")] = toolSpecs();
		return true;
	}

		//Every command otherwise costs a whole process launch on the sending
		//side, which dominates the time for anything the size of a real
		//drawing — a few hundred commands spend minutes in startup alone.
	if (action == QStringLiteral("batch"))
	{
		const QJsonArray commands = command.value(QStringLiteral("commands")).toArray();
		if (commands.isEmpty())
		{
			error = QStringLiteral("batch needs a non-empty commands array");
			return false;
		}

		const bool keep_going = command.value(QStringLiteral("keep_going")).toBool(false);
		QJsonArray results;
		int failures = 0;
		for (const QJsonValue &value : commands)
		{
			const QJsonObject sub = value.toObject();
			QJsonObject sub_result;
			QString sub_error;
			QJsonObject entry;
			entry[QStringLiteral("action")] = sub.value(QStringLiteral("action"));

			if (sub.value(QStringLiteral("action")).toString()
					== QStringLiteral("batch"))
			{
				entry[QStringLiteral("ok")] = false;
				entry[QStringLiteral("error")] = QStringLiteral("a batch cannot nest");
			}
			else if (execute(sub, sub_result, sub_error))
			{
				entry[QStringLiteral("ok")] = true;
				entry[QStringLiteral("result")] = sub_result;
			}
			else
			{
				entry[QStringLiteral("ok")] = false;
				entry[QStringLiteral("error")] = sub_error;
			}

			if (!entry.value(QStringLiteral("ok")).toBool()) {
				++failures;
			}
			results << entry;
			if (failures && !keep_going) {
				break;
			}
		}

		result[QStringLiteral("results")] = results;
		result[QStringLiteral("count")] = results.size();
		result[QStringLiteral("failures")] = failures;
			//The batch itself succeeded if it ran; whether each command did is
			//in the per-command entries, so one bad command in three hundred
			//does not throw away the report on the other two hundred.
		return true;
	}

	if (action == QStringLiteral("list_projects"))
	{
		QJsonArray array;
		const auto projects = openedProjects();
		for (int i = 0 ; i < projects.size() ; ++i)
		{
			QJsonObject object;
			object[QStringLiteral("index")] = i;
			object[QStringLiteral("path")] = projects.at(i)->filePath();
			object[QStringLiteral("title")] = projects.at(i)->title();
			object[QStringLiteral("sheet_count")] = projects.at(i)->diagrams().size();
			array << object;
		}
		result[QStringLiteral("projects")] = array;
		return true;
	}

	if (action == QStringLiteral("new_project"))
	{
		QETDiagramEditor *editor = firstEditor();
		if (!editor)
		{
			error = QStringLiteral("no diagram editor is open");
			return false;
		}
		if (!editor->newProject())
		{
			error = QStringLiteral("the editor refused to create a project");
			return false;
		}

		const auto projects = openedProjects();
		QETProject *project = projects.isEmpty() ? nullptr : projects.last();
		if (!project)
		{
			error = QStringLiteral("the new project could not be found back");
			return false;
		}

		QString path;
		if (takeString(command, QStringLiteral("path"), path) && !path.isEmpty()) {
			project->setFilePath(path);
		}
		QString title;
		if (takeString(command, QStringLiteral("title"), title)) {
			project->setTitle(title);
		}

		result[QStringLiteral("project")] = projects.size() - 1;
		result[QStringLiteral("path")] = project->filePath();
		return true;
	}

	if (action == QStringLiteral("open_project"))
	{
		QETDiagramEditor *editor = firstEditor();
		if (!editor)
		{
			error = QStringLiteral("no diagram editor is open");
			return false;
		}
		QString path;
		if (!takeString(command, QStringLiteral("path"), path) || path.isEmpty())
		{
			error = QStringLiteral("open_project needs a path");
			return false;
		}
		if (!editor->openAndAddProject(path))
		{
			error = QStringLiteral("could not open ") + path;
			return false;
		}
		result[QStringLiteral("project")] = openedProjects().size() - 1;
		return true;
	}

	if (action == QStringLiteral("save_project"))
	{
		QETProject *project = resolveProject(command, error);
		if (!project) {
			return false;
		}

		QString path;
		if (takeString(command, QStringLiteral("path"), path) && !path.isEmpty()) {
			project->setFilePath(path);
		}
		if (project->filePath().isEmpty())
		{
			error = QStringLiteral("the project has no file path — pass one");
			return false;
		}

		const QETResult write_result = project->write();
		if (!write_result.isOk())
		{
			error = write_result.errorMessage();
			return false;
		}
			//write() clears the options flag but not the undo stack, and the
			//close test (the editor's own) reads both — so a project saved here
			//still counted as dirty. The editor clears the stack on save; marking
			//it clean is enough and keeps the undo history.
		project->undoStack()->setClean();
		result[QStringLiteral("path")] = project->filePath();
		return true;
	}

	if (action == QStringLiteral("close_project"))
	{
		QETProject *project = resolveProject(command, error);
		if (!project) {
			return false;
		}
		QETDiagramEditor *editor = nullptr;
		ProjectView *project_view = projectViewFor(project, &editor);
		if (!editor)
		{
			error = QStringLiteral("no editor shows this project");
			return false;
		}

		const bool discard = command.value(QStringLiteral("discard")).toBool(false);
		const QString path = project->filePath();
			//Same test the editor applies before it would ask the user.
		const bool unsaved = project->projectOptionsWereModified()
				|| !project->undoStack()->isClean()
				|| project->filePath().isEmpty();
		if (unsaved && !discard)
		{
			error = QStringLiteral("the project has unsaved changes — "
					       "save_project first, or pass discard: true");
			return false;
		}
			//The editor asks before dropping changes, through a modal dialog
			//that would hang this channel. Discarding means making the project
			//look saved: a clean undo stack, no pending option change, and a
			//file path — a throwaway name for a project that never had one.
			//Nothing is written: the close path returns before any write.
		if (discard)
		{
			project->undoStack()->setClean();
			project->setModified(false);
			if (project->filePath().isEmpty())
			{
				project->setFilePath(QDir::temp().filePath(
					QStringLiteral("qet-discarded-%1.qet")
					.arg(QUuid::createUuid().toString(QUuid::WithoutBraces))));
			}
		}
		if (!editor->closeProject(project_view))
		{
			error = QStringLiteral("the editor refused to close the project");
			return false;
		}
		result[QStringLiteral("closed")] = true;
		result[QStringLiteral("path")] = path;
		result[QStringLiteral("remaining_projects")] = openedProjects().size();
		return true;
	}

	if (action == QStringLiteral("add_sheet"))
	{
		QETProject *project = resolveProject(command, error);
		if (!project) {
			return false;
		}

		const int index = command.contains(QStringLiteral("index"))
				? command.value(QStringLiteral("index")).toInt()
				: -1;
		Diagram *diagram = project->addNewDiagram(index);
		if (!diagram)
		{
			error = QStringLiteral("the project refused to add a sheet");
			return false;
		}
		if (!applyFolioProperties(diagram, command, error)) {
			return false;
		}
		result = folioToJson(diagram);
		return true;
	}

		//What a NEW sheet starts with: the project's default title block,
		//grid and wire properties (and the project's title). Fields given
		//are set, the same fields add_sheet takes; the reply is the current
		//defaults. Not undoable, like the editor's project properties.
	if (action == QStringLiteral("project_defaults"))
	{
		QETProject *project = resolveProject(command, error);
		if (!project) {
			return false;
		}
		TitleBlockProperties title_block = project->defaultTitleBlockProperties();
		BorderProperties border = project->defaultBorderProperties();
		if (!applySheetFields(title_block, border, command, error)) {
			return false;
		}
		ConductorProperties wire = project->defaultConductorProperties();
		QString value;
		bool wire_changed = false;
		if (takeString(command, QStringLiteral("wire_color"), value)) { wire.m_wire_color = value; wire_changed = true; }
		if (takeString(command, QStringLiteral("wire_section"), value)) { wire.m_wire_section = value; wire_changed = true; }
		if (takeString(command, QStringLiteral("wire_text"), value)) { wire.text = value; wire_changed = true; }
		if (title_block != project->defaultTitleBlockProperties()) project->setDefaultTitleBlockProperties(title_block);
		if (border != project->defaultBorderProperties()) project->setDefaultBorderProperties(border);
		if (wire_changed) project->setDefaultConductorProperties(wire);
		if (takeString(command, QStringLiteral("project_title"), value)) project->setTitle(value);

		const TitleBlockProperties now = project->defaultTitleBlockProperties();
		const BorderProperties grid = project->defaultBorderProperties();
		const ConductorProperties w = project->defaultConductorProperties();
		result[QStringLiteral("project_title")] = project->title();
		result[QStringLiteral("author")] = now.author;
		result[QStringLiteral("title")] = now.title;
		result[QStringLiteral("filename")] = now.filename;
		result[QStringLiteral("plant")] = now.plant;
		result[QStringLiteral("locmach")] = now.locmach;
		result[QStringLiteral("indexrev")] = now.indexrev;
		result[QStringLiteral("sheet_label")] = now.folio;
		result[QStringLiteral("columns")] = grid.columns_count;
		result[QStringLiteral("columns_width")] = grid.columns_width;
		result[QStringLiteral("rows")] = grid.rows_count;
		result[QStringLiteral("rows_height")] = grid.rows_height;
		result[QStringLiteral("wire_color")] = w.m_wire_color;
		result[QStringLiteral("wire_section")] = w.m_wire_section;
		result[QStringLiteral("wire_text")] = w.text;
		return true;
	}

	if (action == QStringLiteral("set_sheet"))
	{
		Diagram *diagram = resolveDiagram(command, error);
		if (!diagram) {
			return false;
		}
		if (!applyFolioProperties(diagram, command, error)) {
			return false;
		}
		result = folioToJson(diagram);
		return true;
	}

	if (action == QStringLiteral("list_sheets"))
	{
		QETProject *project = resolveProject(command, error);
		if (!project) {
			return false;
		}
		QJsonArray array;
		for (Diagram *diagram : project->diagrams()) {
			array << folioToJson(diagram);
		}
		result[QStringLiteral("sheets")] = array;
		return true;
	}

	if (action == QStringLiteral("add_symbol"))
	{
		Diagram *diagram = resolveDiagram(command, error);
		if (!diagram) {
			return false;
		}

		QString path;
		if (!takeString(command, QStringLiteral("path"), path) || path.isEmpty())
		{
			error = QStringLiteral("add_symbol needs a path "
					       "(common://…, custom://… or an absolute .elmt path)");
			return false;
		}

		ElementsLocation location(path);
		if (!location.isElement() || !location.exist())
		{
			error = QStringLiteral("no symbol at ") + path;
			return false;
		}

			//The element has to live in the project's own collection,
			//otherwise the project is not self contained once saved.
			//When the project already embeds a different symbol under the
			//same name (a regenerated library file), decide here instead of
			//raising the GUI's "Integration of a symbol" dialog, which would
			//block the GUI thread and with it this channel.
		int on_conflict = QET::Rename;                       // coexist
		const QString policy = command.value(QStringLiteral("on_conflict")).toString();
		if (policy == QStringLiteral("replace")) {
			on_conflict = QET::Erase;
		} else if (policy == QStringLiteral("keep")) {
			on_conflict = QET::Ignore;
		} else if (!policy.isEmpty() && policy != QStringLiteral("coexist")) {
			error = QStringLiteral("on_conflict must be coexist, replace or keep");
			return false;
		}
		QETProject *target_project = diagram->project();
		const int previous_policy = target_project->importConflictAction();
		target_project->setImportConflictAction(on_conflict);
		ElementsLocation imported = target_project->importElement(location);
		target_project->setImportConflictAction(previous_policy);
		if (!imported.exist())
		{
			error = QStringLiteral("could not import ") + path
					+ QStringLiteral(" into the project library");
			return false;
		}

		int state = 0;
		Element *element = ElementFactory::Instance()->createElement(
					ElementsLocation(imported.projectCollectionPath()),
					nullptr,
					&state);
		if (state)
		{
			delete element;
			error = QStringLiteral("could not build the symbol at ") + path;
			return false;
		}

		QPointF pos(command.value(QStringLiteral("x")).toDouble(),
			    command.value(QStringLiteral("y")).toDouble());
		if (command.value(QStringLiteral("snap")).toBool(true)) {
			pos = Diagram::snapToGrid(pos);
		}
		element->setRotation(command.value(QStringLiteral("rotation")).toDouble());

			//Element informations are applied before the element reaches the
			//scene, so the folio only ever sees the finished element.
		const QJsonObject info = command.value(QStringLiteral("info")).toObject();
		QString label;
			//Read the label before testing info: inside an || a non-empty
			//info would short-circuit the read and silently drop the label.
		const bool has_label = takeString(command, QStringLiteral("label"), label);
		if (!info.isEmpty() || has_label)
		{
			DiagramContext context = element->elementInformations();
			for (const QString &key : info.keys()) {
				context.addValue(key, info.value(key).toVariant());
			}
			if (has_label) {
				context.addValue(QStringLiteral("label"), label);
			}
			element->setElementInformations(context);
		}

		diagram->undoStack().push(
					new AddGraphicsObjectCommand(element, diagram, pos));

		result = elementToJson(element);
		return true;
	}

	if (action == QStringLiteral("move_symbol"))
	{
		QETProject *project = resolveProject(command, error);
		if (!project) {
			return false;
		}
		Element *element = elementByUuid(
					project,
					command.value(QStringLiteral("uuid")).toString());
		if (!element)
		{
			error = QStringLiteral("no symbol with uuid ")
					+ command.value(QStringLiteral("uuid")).toString();
			return false;
		}

		Diagram *diagram = element->diagram();
		if (command.contains(QStringLiteral("x")) || command.contains(QStringLiteral("y")))
		{
			QPointF pos(command.contains(QStringLiteral("x"))
					? command.value(QStringLiteral("x")).toDouble()
					: element->pos().x(),
				    command.contains(QStringLiteral("y"))
					? command.value(QStringLiteral("y")).toDouble()
					: element->pos().y());
			if (command.value(QStringLiteral("snap")).toBool(true)) {
				pos = Diagram::snapToGrid(pos);
			}
			auto *undo = new QPropertyUndoCommand(
						element, "pos",
						QVariant(element->pos()), QVariant(pos));
			undo->setText(QObject::tr("Move a symbol", "undo caption"));
			diagram->undoStack().push(undo);
		}
		if (command.contains(QStringLiteral("rotation")))
		{
			auto *undo = new QPropertyUndoCommand(
						element, "rotation",
						QVariant(element->rotation()),
						QVariant(command.value(QStringLiteral("rotation")).toDouble()));
			undo->setText(QObject::tr("Rotate a symbol", "undo caption"));
			diagram->undoStack().push(undo);
		}

		result = elementToJson(element);
		return true;
	}

	if (action == QStringLiteral("set_symbol_info"))
	{
		QETProject *project = resolveProject(command, error);
		if (!project) {
			return false;
		}
		Element *element = elementByUuid(
					project,
					command.value(QStringLiteral("uuid")).toString());
		if (!element)
		{
			error = QStringLiteral("no symbol with uuid ")
					+ command.value(QStringLiteral("uuid")).toString();
			return false;
		}

		const QJsonObject info = command.value(QStringLiteral("info")).toObject();
		if (info.isEmpty())
		{
			error = QStringLiteral("set_symbol_info needs a non-empty info object");
			return false;
		}

		const DiagramContext old_info = element->elementInformations();
		DiagramContext new_info = old_info;
		for (const QString &key : info.keys()) {
			new_info.addValue(key, info.value(key).toVariant());
		}

		element->diagram()->undoStack().push(
					new ChangeElementInformationCommand(element, old_info, new_info));

		result = elementToJson(element);
		return true;
	}

	if (action == QStringLiteral("link_symbols"))
	{
		QETProject *project = resolveProject(command, error);
		if (!project) {
			return false;
		}
		Element *element = elementByUuid(
					project, command.value(QStringLiteral("uuid")).toString());
		Element *target = elementByUuid(
					project, command.value(QStringLiteral("to_uuid")).toString());
		if (!element || !target)
		{
			error = QStringLiteral("link_symbols needs uuid and to_uuid of two "
					       "placed symbols");
			return false;
		}
		if (element == target)
		{
			error = QStringLiteral("a symbol cannot be linked to itself");
			return false;
		}

			//A folio report only accepts its opposite number: a "next" arrow
			//pairs with a "coming" arrow and nothing else. Saying so here beats
			//a silent no-op that leaves the sheets uncrossreferenced.
		const int kind = element->linkType();
		const int other = target->linkType();
		const bool report_pair =
				(kind == Element::NextReport && other == Element::PreviousReport)
				|| (kind == Element::PreviousReport && other == Element::NextReport);
		const bool master_slave =
				(kind == Element::Master && other == Element::Slave)
				|| (kind == Element::Slave && other == Element::Master);
		if (!report_pair && !master_slave)
		{
			error = QStringLiteral("%1 (%2) cannot link to %3 (%4) — a sheet reference "
					       "pairs with its opposite reference, a master with a slave")
					.arg(element->actualLabel(), element->linkTypeToString(),
					     target->actualLabel(), target->linkTypeToString());
			return false;
		}

		auto *undo = new LinkElementCommand(element);
		undo->setLink(target);
		if (element->diagram()) {
			element->diagram()->undoStack().push(undo);
		} else {
			undo->redo();
			delete undo;
		}

		if (element->linkedElements().isEmpty())
		{
			error = QStringLiteral("the link was refused by %1")
					.arg(element->actualLabel());
			return false;
		}

		result = elementToJson(element);
		QJsonArray linked;
		for (Element *e : element->linkedElements()) {
			linked << e->uuid().toString();
		}
		result[QStringLiteral("linked_to")] = linked;
		return true;
	}

	if (action == QStringLiteral("unlink_symbols"))
	{
		QETProject *project = resolveProject(command, error);
		if (!project) {
			return false;
		}
		Element *element = elementByUuid(
					project, command.value(QStringLiteral("uuid")).toString());
		if (!element)
		{
			error = QStringLiteral("no symbol with uuid ")
					+ command.value(QStringLiteral("uuid")).toString();
			return false;
		}
		const int before = element->linkedElements().size();
			//An empty link list is how the editor unlinks: the command
			//relinks to exactly that list, i.e. to nothing.
		auto *undo = new LinkElementCommand(element);
		undo->setLink(QList<Element *>());
		if (element->diagram()) {
			element->diagram()->undoStack().push(undo);
		} else {
			undo->redo();
			delete undo;
		}
		result = elementToJson(element);
		result[QStringLiteral("unlinked")] = before;
		return true;
	}

	if (action == QStringLiteral("delete_symbols"))
	{
		QETProject *project = resolveProject(command, error);
		if (!project) {
			return false;
		}
		QStringList ids;
		for (const QJsonValue &value : command.value(QStringLiteral("uuids")).toArray()) {
			ids << value.toString();
		}
		if (command.contains(QStringLiteral("uuid"))) {
			ids << command.value(QStringLiteral("uuid")).toString();
		}
		ids.removeDuplicates();
		if (ids.isEmpty())
		{
			error = QStringLiteral("delete_symbols needs uuids (a list) or uuid");
			return false;
		}
			//All or nothing: a typo in one uuid must not half-delete a drawing.
		QHash<Diagram *, QList<Element *>> by_sheet;
		QStringList missing;
		for (const QString &id : ids)
		{
			Element *element = elementByUuid(project, id);
			if (!element || !element->diagram()) {
				missing << id;
			} else {
				by_sheet[element->diagram()] << element;
			}
		}
		if (!missing.isEmpty())
		{
			error = QStringLiteral("no symbol with uuid ") + missing.join(QStringLiteral(", "));
			return false;
		}
		for (auto it = by_sheet.constBegin(); it != by_sheet.constEnd(); ++it)
		{
			if (it.key()->isReadOnly())
			{
				error = QStringLiteral("sheet %1 is read only").arg(it.key()->title());
				return false;
			}
		}

		int symbols = 0;
		int wires = 0;
		QJsonArray deleted;
		for (auto it = by_sheet.constBegin(); it != by_sheet.constEnd(); ++it)
		{
			Diagram *diagram = it.key();
				//The editor's Delete key works from the selection: DiagramContent
				//sorts the selected symbols' wires into the lists the delete
				//command removes. Borrow the selection for the same result,
				//then hand it back.
			const QList<QGraphicsItem *> previously_selected = diagram->selectedItems();
			QSet<QGraphicsItem *> doomed;
			diagram->clearSelection();
			for (Element *element : it.value())
			{
				deleted << elementToJson(element);
				element->setSelected(true);
				doomed << element;
				for (Terminal *terminal : element->terminals()) {
					for (Conductor *conductor : terminal->conductors()) {
						doomed << conductor;
					}
				}
			}
			DiagramContent content(diagram);
			symbols += content.m_elements.size();
			wires += content.conductors(DiagramContent::AnyConductor).size();
			diagram->undoStack().push(new DeleteQGraphicsItemCommand(diagram, content));
			for (QGraphicsItem *item : previously_selected) {
				if (!doomed.contains(item) && item->scene() == diagram) {
					item->setSelected(true);
				}
			}
		}
		result[QStringLiteral("deleted_symbols")] = symbols;
		result[QStringLiteral("deleted_wires")] = wires;
		result[QStringLiteral("symbols")] = deleted;
		return true;
	}

	if (action == QStringLiteral("add_symbol_text"))
	{
		QETProject *project = resolveProject(command, error);
		if (!project) {
			return false;
		}
		Element *element = elementByUuid(
					project, command.value(QStringLiteral("uuid")).toString());
		if (!element)
		{
			error = QStringLiteral("no symbol with uuid ")
					+ command.value(QStringLiteral("uuid")).toString();
			return false;
		}
		QString text;
		QString info_name;
		const bool has_text = takeString(command, QStringLiteral("text"), text);
		const bool has_info = takeString(command, QStringLiteral("info_name"), info_name);
		if (has_text == has_info)
		{
			error = QStringLiteral("add_symbol_text needs exactly one of text (a free "
					       "text on the symbol) or info_name (a text showing "
					       "that information field)");
			return false;
		}

		auto *text_item = new DynamicElementTextItem(element);
		if (has_text)
		{
			text_item->setTextFrom(DynamicElementTextItem::UserText);
			text_item->setText(text);
		}
		else
		{
			text_item->setTextFrom(DynamicElementTextItem::ElementInfo);
			text_item->setInfoName(info_name);
		}
		text_item->setPos(command.value(QStringLiteral("x")).toDouble(),
				  command.value(QStringLiteral("y")).toDouble());
		if (command.contains(QStringLiteral("rotation"))) {
			text_item->setRotation(command.value(QStringLiteral("rotation")).toDouble());
		}
		if (command.contains(QStringLiteral("font_size")))
		{
			QFont font = text_item->font();
			font.setPointSizeF(command.value(QStringLiteral("font_size")).toDouble());
			text_item->setFont(font);
		}
		text_item->setKeepVisualRotation(
					command.value(QStringLiteral("keep_visual_rotation")).toBool(false));

		if (element->diagram()) {
			element->diagram()->undoStack().push(new AddElementTextCommand(element, text_item));
		} else {
			element->addDynamicTextItem(text_item);
		}
		result = elementToJson(element);
		return true;
	}

	if (action == QStringLiteral("move_symbol_text"))
	{
		QETProject *project = resolveProject(command, error);
		if (!project) {
			return false;
		}
		Element *element = elementByUuid(
					project, command.value(QStringLiteral("uuid")).toString());
		if (!element)
		{
			error = QStringLiteral("no symbol with uuid ")
					+ command.value(QStringLiteral("uuid")).toString();
			return false;
		}

			//"label" is the one worth defaulting to: it is the text an element
			//always has, and the one that collides with the symbol.
		QString info_name = QStringLiteral("label");
		takeString(command, QStringLiteral("info_name"), info_name);
			//A user text has no info name; it is picked by what it says.
		QString match_text;
		const bool by_content = takeString(command, QStringLiteral("match_text"), match_text);

		DynamicElementTextItem *text_item = nullptr;
		QStringList available;
		for (DynamicElementTextItem *candidate : element->dynamicTextItems())
		{
			available << (candidate->infoName().isEmpty()
				      ? QStringLiteral("\"%1\"").arg(candidate->toPlainText())
				      : candidate->infoName());
			const bool hit = by_content
					? candidate->toPlainText() == match_text
					: candidate->infoName() == info_name;
			if (hit)
			{
				text_item = candidate;
				break;
			}
		}
		if (!text_item)
		{
			error = QStringLiteral("%1 has no text %2 (has: %3)")
					.arg(element->actualLabel(),
					     by_content ? QStringLiteral("reading \"%1\"").arg(match_text)
							: QStringLiteral("named ") + info_name,
					     available.join(QStringLiteral(", ")));
			return false;
		}

			//New content, for a user text (an information text derives its
			//content and would just be overwritten again).
		QString new_text;
		if (takeString(command, QStringLiteral("text"), new_text)
				&& new_text != text_item->toPlainText())
		{
			auto *undo = new QPropertyUndoCommand(
						text_item, "text",
						QVariant(text_item->toPlainText()), QVariant(new_text));
			undo->setText(QObject::tr("Edit a symbol text", "undo caption"));
			if (element->diagram()) {
				element->diagram()->undoStack().push(undo);
			} else {
				undo->redo();
				delete undo;
			}
		}

		const QPointF old_pos = text_item->pos();
		QPointF new_pos = old_pos;
		if (command.contains(QStringLiteral("x"))) {
			new_pos.setX(command.value(QStringLiteral("x")).toDouble());
		}
		if (command.contains(QStringLiteral("y"))) {
			new_pos.setY(command.value(QStringLiteral("y")).toDouble());
		}
		if (command.contains(QStringLiteral("dx"))) {
			new_pos.setX(new_pos.x() + command.value(QStringLiteral("dx")).toDouble());
		}
		if (command.contains(QStringLiteral("dy"))) {
			new_pos.setY(new_pos.y() + command.value(QStringLiteral("dy")).toDouble());
		}

		if (new_pos != old_pos)
		{
				//Same command the editor pushes when these texts are dragged
				//(see ElementTextsMover).
			auto *undo = new QPropertyUndoCommand(
						text_item, "pos", QVariant(old_pos), QVariant(new_pos));
			undo->setText(QObject::tr("Move a symbol text", "undo caption"));
			if (element->diagram()) {
				element->diagram()->undoStack().push(undo);
			} else {
				undo->redo();
				delete undo;
			}
		}

			//A tag turned sideways by a rotated symbol is straightened by
			//setting its own angle, the same property the editor's "Choose
			//texts orientation" writes.
		if (command.contains(QStringLiteral("rotation")))
		{
			const double rotation = command.value(QStringLiteral("rotation")).toDouble();
			if (rotation != text_item->rotation())
			{
				auto *undo = new QPropertyUndoCommand(
							text_item, "rotation",
							QVariant(text_item->rotation()), QVariant(rotation));
				undo->setText(QObject::tr("Rotate symbol text", "undo caption"));
				if (element->diagram()) {
					element->diagram()->undoStack().push(undo);
				} else {
					undo->redo();
					delete undo;
				}
			}
		}

			//The point size, for the times a text has to FIT: a sheet
			//reference next to a column of terminals is the case that asked
			//for this — the label box is 22 scene units tall on a 20 unit pin
			//pitch, so neighbouring references overlap by 2 whatever their
			//position, and only a smaller text actually resolves it.
		if (command.contains(QStringLiteral("text_size")))
		{
				//Read it as a double and round: a caller that sends 8 as a
				//JSON double gets the same answer as one that sends an int,
				//instead of a puzzling "must be positive" on a positive number.
			const QJsonValue raw_size = command.value(QStringLiteral("text_size"));
			const int size = qRound(raw_size.toDouble(raw_size.toInt()));
			if (size <= 0)
			{
				error = QStringLiteral("text_size must be a positive point size, got ")
						+ QString::number(raw_size.toDouble(raw_size.toInt()));
				return false;
			}
			QFont font = text_item->font();
			if (font.pointSize() != size)
			{
				font.setPointSize(size);
				auto *undo = new QPropertyUndoCommand(
							text_item, "font",
							QVariant(text_item->font()), QVariant(font));
				undo->setText(QObject::tr("Resize a symbol text", "undo caption"));
				if (element->diagram()) {
					element->diagram()->undoStack().push(undo);
				} else {
					undo->redo();
					delete undo;
				}
			}
		}

		result = elementToJson(element);
		return true;
	}

	if (action == QStringLiteral("list_symbols"))
	{
		QETProject *project = resolveProject(command, error);
		if (!project) {
			return false;
		}

		QList<Diagram *> diagrams;
		if (command.contains(QStringLiteral("sheet")))
		{
			Diagram *diagram = resolveDiagram(command, error);
			if (!diagram) {
				return false;
			}
			diagrams << diagram;
		}
		else {
			diagrams = project->diagrams();
		}

		QJsonArray array;
		for (Diagram *diagram : diagrams)
		{
			for (Element *element : diagram->elements()) {
				array << elementToJson(element);
			}
		}
		result[QStringLiteral("symbols")] = array;
		return true;
	}

	if (action == QStringLiteral("add_text"))
	{
		Diagram *diagram = resolveDiagram(command, error);
		if (!diagram) {
			return false;
		}

		auto *item = new IndependentTextItem(
					command.value(QStringLiteral("text")).toString());
		const QPointF pos(command.value(QStringLiteral("x")).toDouble(),
				  command.value(QStringLiteral("y")).toDouble());
		diagram->undoStack().push(
					new AddGraphicsObjectCommand(item, diagram, pos));

		result[QStringLiteral("item_type")] = QStringLiteral("text");
		result[QStringLiteral("sheet")] = diagram->project()->folioIndex(diagram);
		result[QStringLiteral("x")] = pos.x();
		result[QStringLiteral("y")] = pos.y();
		return true;
	}

		//Independent texts have no uuid: a sheet's texts are addressed by
		//their content (match_text / prefix) or by the index list_texts
		//reports (texts sorted top-to-bottom, left-to-right).
	if (action == QStringLiteral("list_texts"))
	{
		Diagram *diagram = resolveDiagram(command, error);
		if (!diagram) {
			return false;
		}
		QJsonArray texts;
		int index = 0;
		for (IndependentTextItem *item : sheetTexts(diagram)) {
			texts << textToJson(item, index++);
		}
		result[QStringLiteral("sheet")] = diagram->project()->folioIndex(diagram);
		result[QStringLiteral("texts")] = texts;
		result[QStringLiteral("text_count")] = texts.size();
		return true;
	}

	if (action == QStringLiteral("set_text") || action == QStringLiteral("delete_texts"))
	{
		Diagram *diagram = resolveDiagram(command, error);
		if (!diagram) {
			return false;
		}
		if (diagram->isReadOnly())
		{
			error = QStringLiteral("sheet %1 is read only").arg(diagram->title());
			return false;
		}
		const QList<IndependentTextItem *> all = sheetTexts(diagram);
		QList<IndependentTextItem *> hits;
		QString match;
		if (command.contains(QStringLiteral("index")))
		{
			const int index = command.value(QStringLiteral("index")).toInt(-1);
			if (index < 0 || index >= all.size())
			{
				error = QStringLiteral("index %1 out of range (the sheet has %2 texts)")
						.arg(index).arg(all.size());
				return false;
			}
			hits << all.at(index);
		}
		else if (takeString(command, QStringLiteral("match_text"), match))
		{
			for (IndependentTextItem *item : all) {
				if (item->toPlainText() == match) {
					hits << item;
				}
			}
		}
		else if (takeString(command, QStringLiteral("prefix"), match))
		{
			for (IndependentTextItem *item : all) {
				if (item->toPlainText().startsWith(match)) {
					hits << item;
				}
			}
		}
		else if (action == QStringLiteral("delete_texts")
			 && command.value(QStringLiteral("all")).toBool())
		{
			hits = all;
		}
		else
		{
			error = action + QStringLiteral(" needs index, match_text or prefix")
					+ (action == QStringLiteral("delete_texts")
					   ? QStringLiteral(" (or all: true)") : QString());
			return false;
		}
		if (hits.isEmpty())
		{
			error = QStringLiteral("no text on the sheet matches \"%1\"").arg(match);
			return false;
		}

		if (action == QStringLiteral("delete_texts"))
		{
			DiagramContent content;
			QJsonArray deleted;
			int index = 0;
			for (IndependentTextItem *item : hits) {
				content.m_text_fields << item;
				deleted << textToJson(item, index++);
			}
			diagram->undoStack().push(new DeleteQGraphicsItemCommand(diagram, content));
			result[QStringLiteral("deleted_texts")] = hits.size();
			result[QStringLiteral("texts")] = deleted;
			return true;
		}

			//set_text edits ONE text; an ambiguous match is refused so a
			//prefix never rewrites the wrong note.
		if (hits.size() > 1)
		{
			error = QStringLiteral("%1 texts match; use index (from list_texts) or the exact match_text")
					.arg(hits.size());
			return false;
		}
		IndependentTextItem *item = hits.first();
		QString new_text;
		if (takeString(command, QStringLiteral("text"), new_text)
		    && new_text != item->toPlainText())
		{
				//Not ChangeDiagramTextCommand: it applies the text with
				//setHtml, which folds every newline of a multi-line note
				//into one line. The plainText property keeps them.
			auto *undo = new QPropertyUndoCommand(
						item, "plainText",
						QVariant(item->toPlainText()), QVariant(new_text));
			undo->setText(QObject::tr("Edit the text", "undo caption"));
			diagram->undoStack().push(undo);
		}
		QPointF target = item->pos();
		bool moved = false;
		if (command.contains(QStringLiteral("x"))) {
			target.setX(command.value(QStringLiteral("x")).toDouble());
			moved = true;
		}
		if (command.contains(QStringLiteral("y"))) {
			target.setY(command.value(QStringLiteral("y")).toDouble());
			moved = true;
		}
		if (command.contains(QStringLiteral("dx"))) {
			target.rx() += command.value(QStringLiteral("dx")).toDouble();
			moved = true;
		}
		if (command.contains(QStringLiteral("dy"))) {
			target.ry() += command.value(QStringLiteral("dy")).toDouble();
			moved = true;
		}
		if (moved && target != item->pos())
		{
			DiagramContent content;
			content.m_text_fields << item;
			moveWithUndo(diagram, content, item, target);
		}
		if (command.contains(QStringLiteral("rotation"))) {
			item->setRotation(command.value(QStringLiteral("rotation")).toDouble());
		}
		result[QStringLiteral("text")] = textToJson(item, all.indexOf(item));
		return true;
	}

	if (action == QStringLiteral("list_tables"))
	{
		Diagram *diagram = resolveDiagram(command, error);
		if (!diagram) {
			return false;
		}
		QJsonArray tables;
		for (QetGraphicsTableItem *table : sheetTables(diagram)) {
			tables << tableToJson(table);
		}
		result[QStringLiteral("sheet")] = diagram->project()->folioIndex(diagram);
		result[QStringLiteral("tables")] = tables;
		result[QStringLiteral("table_count")] = tables.size();
		return true;
	}

	if (action == QStringLiteral("move_table") || action == QStringLiteral("delete_tables"))
	{
		Diagram *diagram = resolveDiagram(command, error);
		if (!diagram) {
			return false;
		}
		if (diagram->isReadOnly())
		{
			error = QStringLiteral("sheet %1 is read only").arg(diagram->title());
			return false;
		}
		const QList<QetGraphicsTableItem *> all = sheetTables(diagram);
		QList<QetGraphicsTableItem *> hits;
		QString key;
		if (takeString(command, QStringLiteral("uuid"), key))
		{
			for (QetGraphicsTableItem *table : all) {
				if (table->uuid().toString() == key) {
					hits << table;
				}
			}
		}
		else if (takeString(command, QStringLiteral("name"), key))
		{
			for (QetGraphicsTableItem *table : all) {
				if (table->tableName() == key) {
					hits << table;
				}
			}
		}
		else if (action == QStringLiteral("delete_tables")
			 && command.value(QStringLiteral("all")).toBool())
		{
			hits = all;
		}
		else
		{
			error = action + QStringLiteral(" needs uuid or name (from list_tables)")
					+ (action == QStringLiteral("delete_tables")
					   ? QStringLiteral(", or all: true") : QString());
			return false;
		}
		if (hits.isEmpty())
		{
			error = QStringLiteral("no table on the sheet matches \"%1\"").arg(key);
			return false;
		}

		if (action == QStringLiteral("delete_tables"))
		{
			DiagramContent content;
			QJsonArray deleted;
			for (QetGraphicsTableItem *table : hits) {
				content.m_tables << table;
				deleted << tableToJson(table);
			}
			diagram->undoStack().push(new DeleteQGraphicsItemCommand(diagram, content));
			result[QStringLiteral("deleted_tables")] = hits.size();
			result[QStringLiteral("tables")] = deleted;
			return true;
		}

		if (hits.size() > 1)
		{
			error = QStringLiteral("%1 tables share that name; use uuid (from list_tables)")
					.arg(hits.size());
			return false;
		}
		QetGraphicsTableItem *table = hits.first();
		QPointF target = table->pos();
		if (command.contains(QStringLiteral("x"))) {
			target.setX(command.value(QStringLiteral("x")).toDouble());
		}
		if (command.contains(QStringLiteral("y"))) {
			target.setY(command.value(QStringLiteral("y")).toDouble());
		}
		if (command.contains(QStringLiteral("dx"))) {
			target.rx() += command.value(QStringLiteral("dx")).toDouble();
		}
		if (command.contains(QStringLiteral("dy"))) {
			target.ry() += command.value(QStringLiteral("dy")).toDouble();
		}
		if (target != table->pos())
		{
			DiagramContent content;
			content.m_tables << table;
			moveWithUndo(diagram, content, table, target);
		}
		result[QStringLiteral("table")] = tableToJson(table);
		return true;
	}

	if (action == QStringLiteral("add_shape"))
	{
		Diagram *diagram = resolveDiagram(command, error);
		if (!diagram) {
			return false;
		}
		if (diagram->isReadOnly())
		{
			error = QStringLiteral("sheet %1 is read only").arg(diagram->title());
			return false;
		}

		static const QHash<QString, QetShapeItem::ShapeType> kinds = {
			{QStringLiteral("line"),      QetShapeItem::Line},
			{QStringLiteral("rectangle"), QetShapeItem::Rectangle},
			{QStringLiteral("ellipse"),   QetShapeItem::Ellipse},
			{QStringLiteral("polygon"),   QetShapeItem::Polygon}
		};
		const QString kind = command.value(QStringLiteral("kind")).toString();
		if (!kinds.contains(kind))
		{
			error = QStringLiteral("add_shape needs kind: line, rectangle, "
					       "ellipse or polygon");
			return false;
		}
		const QetShapeItem::ShapeType type = kinds.value(kind);
		const bool snap = command.value(QStringLiteral("snap")).toBool(true);
		const auto place = [snap](const QPointF &point) {
			return snap ? Diagram::snapToGrid(point) : point;
		};

			//Polygons are given as a list of points; everything else as two
			//corners — the same two clicks the editor's own shape tools take.
		QVector<QPointF> points;
		if (type == QetShapeItem::Polygon)
		{
			for (const QJsonValue &value : command.value(QStringLiteral("points")).toArray())
			{
				const QJsonObject point = value.toObject();
				points << place(QPointF(point.value(QStringLiteral("x")).toDouble(),
							point.value(QStringLiteral("y")).toDouble()));
			}
			if (points.size() < 2)
			{
				error = QStringLiteral("a polygon needs points: at least two {x, y}");
				return false;
			}
		}
		else
		{
			for (const char *keys : {"x1", "x2"})
			{
				if (!command.contains(QString::fromLatin1(keys)))
				{
					error = QStringLiteral("a %1 needs x1, y1, x2, y2 — two opposite "
							       "corners, or the two ends of the line").arg(kind);
					return false;
				}
			}
			points << place(QPointF(command.value(QStringLiteral("x1")).toDouble(),
						command.value(QStringLiteral("y1")).toDouble()))
			       << place(QPointF(command.value(QStringLiteral("x2")).toDouble(),
						command.value(QStringLiteral("y2")).toDouble()));
		}

			//The editor builds shapes with their geometry in scene
			//coordinates and the item itself left at the origin, so a shape
			//reads the same way a wire path does.
		auto *shape = new QetShapeItem(points.at(0), points.at(1), type);
		if (type == QetShapeItem::Polygon) {
			shape->setPolygon(QPolygonF(points));
		} else if (type != QetShapeItem::Line) {
			shape->setRect(QRectF(points.at(0), points.at(1)).normalized());
		}
		if (type == QetShapeItem::Polygon
				&& command.contains(QStringLiteral("closed"))) {
			shape->setClosed(command.value(QStringLiteral("closed")).toBool());
		}
		if (type == QetShapeItem::Rectangle)
		{
			if (command.contains(QStringLiteral("x_radius"))) {
				shape->setXRadius(command.value(QStringLiteral("x_radius")).toDouble());
			}
			if (command.contains(QStringLiteral("y_radius"))) {
				shape->setYRadius(command.value(QStringLiteral("y_radius")).toDouble());
			}
		}

		QPen pen;
		QBrush brush;
		if (!applyShapeStyle(shape, command, pen, brush, error))
		{
			delete shape;
			return false;
		}
		shape->setPen(pen);
		shape->setBrush(brush);
		if (command.contains(QStringLiteral("z"))) {
			shape->setZValue(command.value(QStringLiteral("z")).toDouble());
		}

		diagram->undoStack().push(new AddGraphicsObjectCommand(shape, diagram));
		result[QStringLiteral("shape")] =
				shapeToJson(shape, sheetShapes(diagram).indexOf(shape));
		result[QStringLiteral("sheet")] = diagram->project()->folioIndex(diagram);
		return true;
	}

	if (action == QStringLiteral("list_shapes"))
	{
		Diagram *diagram = resolveDiagram(command, error);
		if (!diagram) {
			return false;
		}
		QJsonArray shapes;
		int index = 0;
		for (QetShapeItem *shape : sheetShapes(diagram)) {
			shapes << shapeToJson(shape, index++);
		}
		result[QStringLiteral("sheet")] = diagram->project()->folioIndex(diagram);
		result[QStringLiteral("shapes")] = shapes;
		result[QStringLiteral("shape_count")] = shapes.size();
		return true;
	}

	if (action == QStringLiteral("set_shape")
			|| action == QStringLiteral("delete_shapes"))
	{
		Diagram *diagram = resolveDiagram(command, error);
		if (!diagram) {
			return false;
		}
		if (diagram->isReadOnly())
		{
			error = QStringLiteral("sheet %1 is read only").arg(diagram->title());
			return false;
		}
		const QList<QetShapeItem *> all = sheetShapes(diagram);
		QList<QetShapeItem *> hits;
		if (command.contains(QStringLiteral("index")))
		{
			const int index = command.value(QStringLiteral("index")).toInt(-1);
			if (index < 0 || index >= all.size())
			{
				error = QStringLiteral("the sheet has %1 shape(s); no index %2")
						.arg(all.size()).arg(index);
				return false;
			}
			hits << all.at(index);
		}
		else if (action == QStringLiteral("delete_shapes")
			 && command.value(QStringLiteral("all")).toBool())
		{
			hits = all;
		}
		else
		{
			error = action + QStringLiteral(" needs index (from list_shapes)")
					+ (action == QStringLiteral("delete_shapes")
					   ? QStringLiteral(", or all: true") : QString());
			return false;
		}
		if (hits.isEmpty())
		{
			error = QStringLiteral("the sheet has no shape");
			return false;
		}

		if (action == QStringLiteral("delete_shapes"))
		{
			DiagramContent content;
			QJsonArray deleted;
			int index = 0;
			for (QetShapeItem *shape : hits)
			{
				content.m_shapes << shape;
				deleted << shapeToJson(shape, index++);
			}
			diagram->undoStack().push(new DeleteQGraphicsItemCommand(diagram, content));
			result[QStringLiteral("deleted_shapes")] = hits.size();
			result[QStringLiteral("shapes")] = deleted;
			return true;
		}

		QetShapeItem *shape = hits.first();
		const bool snap = command.value(QStringLiteral("snap")).toBool(true);
		const auto place = [snap](const QPointF &point) {
			return snap ? Diagram::snapToGrid(point) : point;
		};

			//Geometry, in the same shape-specific form add_shape takes.
		if (shape->shapeType() == QetShapeItem::Polygon
				&& command.contains(QStringLiteral("points")))
		{
			QPolygonF polygon;
			for (const QJsonValue &value : command.value(QStringLiteral("points")).toArray())
			{
				const QJsonObject point = value.toObject();
				polygon << place(QPointF(point.value(QStringLiteral("x")).toDouble(),
							 point.value(QStringLiteral("y")).toDouble()));
			}
			if (polygon.size() < 2)
			{
				error = QStringLiteral("points needs at least two {x, y}");
				return false;
			}
			auto *undo = new QPropertyUndoCommand(
						shape, "polygon",
						QVariant(shape->polygon()), QVariant(polygon));
			undo->setText(QObject::tr("Reshape a polygon", "undo caption"));
			diagram->undoStack().push(undo);
		}
		else if (shape->shapeType() != QetShapeItem::Polygon
			 && (command.contains(QStringLiteral("x1"))
			     || command.contains(QStringLiteral("x2"))))
		{
			const QLineF current = shape->line();
			const QPointF first = place(QPointF(
					command.contains(QStringLiteral("x1"))
					? command.value(QStringLiteral("x1")).toDouble() : current.x1(),
					command.contains(QStringLiteral("y1"))
					? command.value(QStringLiteral("y1")).toDouble() : current.y1()));
			const QPointF second = place(QPointF(
					command.contains(QStringLiteral("x2"))
					? command.value(QStringLiteral("x2")).toDouble() : current.x2(),
					command.contains(QStringLiteral("y2"))
					? command.value(QStringLiteral("y2")).toDouble() : current.y2()));
			if (shape->shapeType() == QetShapeItem::Line)
			{
				auto *undo = new QPropertyUndoCommand(
							shape, "line",
							QVariant(shape->line()), QVariant(QLineF(first, second)));
				undo->setText(QObject::tr("Reshape a line", "undo caption"));
				diagram->undoStack().push(undo);
			}
			else
			{
				auto *undo = new QPropertyUndoCommand(
							shape, "rect",
							QVariant(shape->rect()),
							QVariant(QRectF(first, second).normalized()));
				undo->setText(QObject::tr("Resize a shape", "undo caption"));
				diagram->undoStack().push(undo);
			}
		}

			//A move shifts the whole shape, geometry and all.
		QPointF target = shape->pos();
		if (command.contains(QStringLiteral("dx"))) {
			target.rx() += command.value(QStringLiteral("dx")).toDouble();
		}
		if (command.contains(QStringLiteral("dy"))) {
			target.ry() += command.value(QStringLiteral("dy")).toDouble();
		}
		if (target != shape->pos())
		{
			auto *undo = new QPropertyUndoCommand(
						shape, "pos", QVariant(shape->pos()), QVariant(target));
			undo->setText(QObject::tr("Move a shape", "undo caption"));
			diagram->undoStack().push(undo);
		}

		QPen pen;
		QBrush brush;
		if (!applyShapeStyle(shape, command, pen, brush, error)) {
			return false;
		}
		if (pen != shape->pen())
		{
			auto *undo = new QPropertyUndoCommand(
						shape, "pen", QVariant(shape->pen()), QVariant(pen));
			undo->setText(QObject::tr("Change a shape's line", "undo caption"));
			diagram->undoStack().push(undo);
		}
		if (brush != shape->brush())
		{
			auto *undo = new QPropertyUndoCommand(
						shape, "brush", QVariant(shape->brush()), QVariant(brush));
			undo->setText(QObject::tr("Change a shape's fill", "undo caption"));
			diagram->undoStack().push(undo);
		}
		if (shape->shapeType() == QetShapeItem::Polygon
				&& command.contains(QStringLiteral("closed"))) {
			shape->setClosed(command.value(QStringLiteral("closed")).toBool());
		}
		if (shape->shapeType() == QetShapeItem::Rectangle)
		{
			if (command.contains(QStringLiteral("x_radius"))) {
				shape->setXRadius(command.value(QStringLiteral("x_radius")).toDouble());
			}
			if (command.contains(QStringLiteral("y_radius"))) {
				shape->setYRadius(command.value(QStringLiteral("y_radius")).toDouble());
			}
		}
		if (command.contains(QStringLiteral("z"))) {
			shape->setZValue(command.value(QStringLiteral("z")).toDouble());
		}

		result[QStringLiteral("shape")] =
				shapeToJson(shape, sheetShapes(diagram).indexOf(shape));
		return true;
	}

	if (action == QStringLiteral("add_image"))
	{
		Diagram *diagram = resolveDiagram(command, error);
		if (!diagram) {
			return false;
		}
		if (diagram->isReadOnly())
		{
			error = QStringLiteral("sheet %1 is read only").arg(diagram->title());
			return false;
		}

		QString path;
		if (!takeString(command, QStringLiteral("path"), path) || path.isEmpty())
		{
			error = QStringLiteral("add_image needs path, an image file on this machine");
			return false;
		}
		const QFileInfo file(path);
		if (!file.exists() || !file.isFile())
		{
			error = QStringLiteral("no file at ") + path;
			return false;
		}
		QImage picture(path);
		if (picture.isNull())
		{
			error = QStringLiteral("%1 is not an image this build can read "
					       "(PNG, JPG, BMP, SVG)").arg(file.fileName());
			return false;
		}

			//Resampling happens BEFORE the pixmap is made: the project file
			//carries the image as base64 PNG, so what is dropped in is what
			//the .qet grows by, whatever it is scaled to on the sheet.
		if (command.contains(QStringLiteral("resample_width")))
		{
			const int pixels = command.value(QStringLiteral("resample_width")).toInt();
			if (pixels <= 0)
			{
				error = QStringLiteral("resample_width must be a positive number of pixels");
				return false;
			}
			picture = picture.scaledToWidth(pixels, Qt::SmoothTransformation);
		}

			//The drawn size: width (or height) is the sheet size wanted, and
			//sets the scale factor; scale sets it directly.
		qreal scale = command.value(QStringLiteral("scale")).toDouble(1.0);
		if (command.contains(QStringLiteral("width")) && picture.width() > 0) {
			scale = command.value(QStringLiteral("width")).toDouble() / picture.width();
		} else if (command.contains(QStringLiteral("height")) && picture.height() > 0) {
			scale = command.value(QStringLiteral("height")).toDouble() / picture.height();
		}
		if (scale <= 0)
		{
			error = QStringLiteral("scale, width and height must be greater than 0");
			return false;
		}

		auto *image = new DiagramImageItem(QPixmap::fromImage(picture));
		image->setScale(scale);
		if (command.contains(QStringLiteral("rotation"))) {
			image->setRotation(command.value(QStringLiteral("rotation")).toDouble());
		}
		if (command.contains(QStringLiteral("z"))) {
			image->setZValue(command.value(QStringLiteral("z")).toDouble());
		}

			//x/y are where the picture's top-left CORNER should land. The
			//item scales about its centre, so its pos is offset from that
			//corner by half the picture times (1 - scale): ask the item
			//itself for the offset — it holds for any scale and rotation —
			//and place the pos so the drawn corner lands where it was asked
			//for, exactly: AddGraphicsObjectCommand holds a QGraphicsObject*,
			//so its setPos is QGraphicsItem's non-virtual one and the grid
			//snapping in QetGraphicsItem::setPos never runs on this path.
		const QPointF corner(command.value(QStringLiteral("x")).toDouble(),
				     command.value(QStringLiteral("y")).toDouble());
		const QPointF offset = image->sceneBoundingRect().topLeft() - image->pos();
		diagram->undoStack().push(
			new AddGraphicsObjectCommand(image, diagram, corner - offset));

		result[QStringLiteral("image")] =
				imageToJson(image, sheetImages(diagram).indexOf(image));
		result[QStringLiteral("sheet")] = diagram->project()->folioIndex(diagram);
		result[QStringLiteral("file")] = file.fileName();
		result[QStringLiteral("file_bytes")] = file.size();
		return true;
	}

	if (action == QStringLiteral("list_images"))
	{
		Diagram *diagram = resolveDiagram(command, error);
		if (!diagram) {
			return false;
		}
		QJsonArray images;
		int index = 0;
		for (DiagramImageItem *image : sheetImages(diagram)) {
			images << imageToJson(image, index++);
		}
		result[QStringLiteral("sheet")] = diagram->project()->folioIndex(diagram);
		result[QStringLiteral("images")] = images;
		result[QStringLiteral("image_count")] = images.size();
		return true;
	}

	if (action == QStringLiteral("move_image")
			|| action == QStringLiteral("delete_images"))
	{
		Diagram *diagram = resolveDiagram(command, error);
		if (!diagram) {
			return false;
		}
		if (diagram->isReadOnly())
		{
			error = QStringLiteral("sheet %1 is read only").arg(diagram->title());
			return false;
		}
		const QList<DiagramImageItem *> all = sheetImages(diagram);
		QList<DiagramImageItem *> hits;
		if (command.contains(QStringLiteral("index")))
		{
			const int index = command.value(QStringLiteral("index")).toInt(-1);
			if (index < 0 || index >= all.size())
			{
				error = QStringLiteral("the sheet has %1 image(s); no index %2")
						.arg(all.size()).arg(index);
				return false;
			}
			hits << all.at(index);
		}
		else if (action == QStringLiteral("delete_images")
			 && command.value(QStringLiteral("all")).toBool())
		{
			hits = all;
		}
		else
		{
			error = action + QStringLiteral(" needs index (from list_images)")
					+ (action == QStringLiteral("delete_images")
					   ? QStringLiteral(", or all: true") : QString());
			return false;
		}
		if (hits.isEmpty())
		{
			error = QStringLiteral("the sheet has no image");
			return false;
		}

		if (action == QStringLiteral("delete_images"))
		{
			DiagramContent content;
			QJsonArray deleted;
			int index = 0;
			for (DiagramImageItem *image : hits)
			{
				content.m_images << image;
				deleted << imageToJson(image, index++);
			}
			diagram->undoStack().push(new DeleteQGraphicsItemCommand(diagram, content));
			result[QStringLiteral("deleted_images")] = hits.size();
			result[QStringLiteral("images")] = deleted;
			return true;
		}

		DiagramImageItem *image = hits.first();

			//Resize BEFORE repositioning: a new scale moves the drawn corner
			//(the picture scales about its centre), and x/y name that corner.
		qreal scale = image->scale();
		if (command.contains(QStringLiteral("scale"))) {
			scale = command.value(QStringLiteral("scale")).toDouble();
		} else if (command.contains(QStringLiteral("width"))
			   && image->boundingRect().width() > 0) {
			scale = command.value(QStringLiteral("width")).toDouble()
					/ image->boundingRect().width();
		} else if (command.contains(QStringLiteral("height"))
			   && image->boundingRect().height() > 0) {
			scale = command.value(QStringLiteral("height")).toDouble()
					/ image->boundingRect().height();
		}
		if (scale <= 0)
		{
			error = QStringLiteral("scale, width and height must be greater than 0");
			return false;
		}
		if (scale != image->scale())
		{
			auto *undo = new QPropertyUndoCommand(
						image, "scale",
						QVariant(image->scale()), QVariant(scale));
			undo->setText(QObject::tr("Resize an image", "undo caption"));
			diagram->undoStack().push(undo);
		}
		if (command.contains(QStringLiteral("rotation")))
		{
			const qreal rotation = command.value(QStringLiteral("rotation")).toDouble();
			if (rotation != image->rotation())
			{
				auto *undo = new QPropertyUndoCommand(
							image, "rotation",
							QVariant(image->rotation()), QVariant(rotation));
				undo->setText(QObject::tr("Rotate an image", "undo caption"));
				diagram->undoStack().push(undo);
			}
		}
		if (command.contains(QStringLiteral("z"))) {
			image->setZValue(command.value(QStringLiteral("z")).toDouble());
		}

			//x/y name the picture's drawn top-left corner, as list_images
			//reports it; dx/dy shift it from where it stands. The offset
			//between the corner and the item's own pos is read back from the
			//item, so it is right for the scale and rotation now in force.
		const QPointF offset = image->sceneBoundingRect().topLeft() - image->pos();
		QPointF corner = image->pos() + offset;
		if (command.contains(QStringLiteral("x"))) {
			corner.setX(command.value(QStringLiteral("x")).toDouble());
		}
		if (command.contains(QStringLiteral("y"))) {
			corner.setY(command.value(QStringLiteral("y")).toDouble());
		}
		if (command.contains(QStringLiteral("dx"))) {
			corner.rx() += command.value(QStringLiteral("dx")).toDouble();
		}
		if (command.contains(QStringLiteral("dy"))) {
			corner.ry() += command.value(QStringLiteral("dy")).toDouble();
		}
			//Snap the CORNER, not the item's pos: the pos is an offset
			//artefact of centre-pivot scaling and putting that on the grid
			//would take the corner off it.
		if (command.value(QStringLiteral("snap")).toBool(true)) {
			corner = Diagram::snapToGrid(corner);
		}
		const QPointF target = corner - offset;
		if (target != image->pos())
		{
			auto *undo = new QPropertyUndoCommand(
						image, "pos",
						QVariant(image->pos()), QVariant(target));
			undo->setText(QObject::tr("Move an image", "undo caption"));
			diagram->undoStack().push(undo);
		}

		result[QStringLiteral("image")] =
				imageToJson(image, sheetImages(diagram).indexOf(image));
		return true;
	}

	if (action == QStringLiteral("add_wire"))
	{
		QETProject *project = resolveProject(command, error);
		if (!project) {
			return false;
		}

		Terminal *t1 = terminalFromJson(
					project,
					command.value(QStringLiteral("from")).toObject(),
					error);
		if (!t1)
		{
			error = QStringLiteral("add_wire from: ") + error;
			return false;
		}
		Terminal *t2 = terminalFromJson(
					project,
					command.value(QStringLiteral("to")).toObject(),
					error);
		if (!t2)
		{
			error = QStringLiteral("add_wire to: ") + error;
			return false;
		}

		Diagram *diagram = t1->diagram();
		if (!diagram || diagram != t2->diagram())
		{
			error = QStringLiteral("both ends must be on the same sheet");
			return false;
		}
			//canBeLinkedTo() is what the GUI asks before it will draw a wire:
			//it rejects a terminal joined to itself, a duplicate of an existing
			//conductor, and a terminal that has already taken all it can.
		if (!t1->canBeLinkedTo(t2))
		{
			error = QStringLiteral("these terminals cannot be linked "
					       "(same terminal, already wired together, "
					       "or the terminal is full)");
			return false;
		}

		Conductor *conductor = new Conductor(t1, t2);

			//Everything below mirrors Terminal::mouseReleaseEvent(), which is
			//the path a wire drawn by hand takes. A conductor joining an
			//existing potential adopts that potential's properties and number
			//rather than being numbered as a new one — replicating it here is
			//what keeps an AI-drawn wire from becoming a second class of wire.
		const QSet<Conductor *> potential = conductor->relatedPotentialConductors();
		ConductorProperties potential_properties;
		bool inherit = false;
		if (!potential.isEmpty())
		{
			inherit = true;
			potential_properties = (*potential.begin())->properties();
			for (Conductor *other : potential) {
				if (other->properties() != potential_properties) {
					inherit = false;
				}
			}
		}

		auto *undo = new QUndoCommand();
		QUndoCommand *add = new AddGraphicsObjectCommand(
					conductor, diagram, QPointF(), undo);
		undo->setText(add->text());

		if (inherit)
		{
			conductor->rSequenceNum() = (*potential.begin())->sequenceNum();
			conductor->setProperties(potential_properties);
		}
		else
		{
			ConductorAutoNumerotation can(conductor, diagram, undo);
			can.numerate();
		}
		diagram->undoStack().push(undo);
		if (inherit) {
			conductor->setProperties(potential_properties);
		}

			//Explicit fields win over whatever the potential or the folio's
			//autonumbering just decided — the caller asked for them by name.
		ConductorProperties properties = conductor->properties();
		bool changed = false;
		QString value;
		if (takeString(command, QStringLiteral("function"), value)) {
			properties.m_function = value; changed = true;
		}
		if (takeString(command, QStringLiteral("tension_protocol"), value)) {
			properties.m_tension_protocol = value; changed = true;
		}
		if (takeString(command, QStringLiteral("wire_color"), value)) {
			properties.m_wire_color = value; changed = true;
		}
		if (takeString(command, QStringLiteral("wire_section"), value)) {
			properties.m_wire_section = value; changed = true;
		}
		if (command.contains(QStringLiteral("line_weight"))) {
			properties.cond_size = command.value(QStringLiteral("line_weight")).toDouble(1); changed = true;
		}
		if (takeString(command, QStringLiteral("bus"), value)) {
			properties.m_bus = value; changed = true;
		}
		if (takeString(command, QStringLiteral("cable"), value)) {
			properties.m_cable = value; changed = true;
		}
		if (changed)
		{
			QVariant old_value, new_value;
			old_value.setValue(conductor->properties());
			new_value.setValue(properties);
			auto *property_undo = new QPropertyUndoCommand(
						conductor, "properties", old_value, new_value);
			property_undo->setText(
						QObject::tr("Edit wire properties", "undo caption"));
			diagram->undoStack().push(property_undo);
		}

		QString text;
		if (takeString(command, QStringLiteral("text"), text))
		{
			ConductorAutoNumerotation can(conductor, diagram);
			can.applyText(text);
		}

		if (command.contains(QStringLiteral("show_text")))
		{
			const bool visible = command.value(QStringLiteral("show_text")).toBool();
			setConductorTextVisible(conductor, visible);
			for (Conductor *related : conductor->relatedPotentialConductors(true)) {
				setConductorTextVisible(related, visible);
			}
		}

		result = conductorToJson(conductor);
		return true;
	}

	if (action == QStringLiteral("list_wires"))
	{
		QETProject *project = resolveProject(command, error);
		if (!project) {
			return false;
		}

		QList<Diagram *> diagrams;
		if (command.contains(QStringLiteral("sheet")))
		{
			Diagram *diagram = resolveDiagram(command, error);
			if (!diagram) {
				return false;
			}
			diagrams << diagram;
		}
		else {
			diagrams = project->diagrams();
		}

		QJsonArray array;
		for (Diagram *diagram : diagrams)
		{
			for (Conductor *conductor : diagram->conductors()) {
				array << conductorToJson(conductor);
			}
		}
		result[QStringLiteral("wires")] = array;
		return true;
	}

	if (action == QStringLiteral("delete_wires"))
	{
		QETProject *project = resolveProject(command, error);
		if (!project) {
			return false;
		}
		QStringList ids;
		for (const QJsonValue &value : command.value(QStringLiteral("ids")).toArray()) {
			ids << value.toString();
		}
		if (command.contains(QStringLiteral("id"))) {
			ids << command.value(QStringLiteral("id")).toString();
		}
		ids.removeDuplicates();

		QHash<Diagram *, QList<Conductor *>> by_sheet;
		if (ids.isEmpty())
		{
			if (!command.value(QStringLiteral("all")).toBool()
					|| !command.contains(QStringLiteral("sheet")))
			{
				error = QStringLiteral("delete_wires needs ids (a list) or id, "
						       "from list_wires — or sheet with all: true");
				return false;
			}
			Diagram *diagram = resolveDiagram(command, error);
			if (!diagram) {
				return false;
			}
			by_sheet[diagram] = diagram->conductors();
		}
		else
		{
				//All or nothing, as delete_symbols is: a typo in one id must
				//not half-strip a potential.
			QStringList missing;
			for (const QString &id : ids)
			{
				Conductor *conductor = conductorById(project, id);
				if (!conductor || !conductor->diagram()) {
					missing << id;
				} else {
					by_sheet[conductor->diagram()] << conductor;
				}
			}
			if (!missing.isEmpty())
			{
				error = QStringLiteral("no wire with id ") + missing.join(QStringLiteral(", "));
				return false;
			}
		}
		for (auto it = by_sheet.constBegin() ; it != by_sheet.constEnd() ; ++it)
		{
			if (it.key()->isReadOnly())
			{
				error = QStringLiteral("sheet %1 is read only").arg(it.key()->title());
				return false;
			}
		}

		int wires = 0;
		QJsonArray deleted;
		for (auto it = by_sheet.constBegin() ; it != by_sheet.constEnd() ; ++it)
		{
			DiagramContent content;
			for (Conductor *conductor : it.value())
			{
				content.m_other_conductors << conductor;
				deleted << conductorToJson(conductor);
			}
			wires += it.value().size();
			it.key()->undoStack().push(
				new DeleteQGraphicsItemCommand(it.key(), content));
		}
		result[QStringLiteral("deleted_wires")] = wires;
		result[QStringLiteral("wires")] = deleted;
		return true;
	}

	if (action == QStringLiteral("set_wire"))
	{
		QETProject *project = resolveProject(command, error);
		if (!project) {
			return false;
		}
		const QString id = command.value(QStringLiteral("id")).toString();
		Conductor *conductor = conductorById(project, id);
		if (!conductor)
		{
			error = QStringLiteral("no wire with id ") + id;
			return false;
		}

			//A wire number belongs to the whole potential, not to one segment,
			//so text goes through ConductorAutoNumerotation::applyText() which
			//propagates it — and pushes its own undo command.
		QString text;
		const bool has_text = takeString(command, QStringLiteral("text"), text);

		ConductorProperties properties = conductor->properties();
		bool other_changed = false;
		QString value;
		if (takeString(command, QStringLiteral("formula"), value)) {
			properties.m_formula = value; other_changed = true;
		}
		if (takeString(command, QStringLiteral("function"), value)) {
			properties.m_function = value; other_changed = true;
		}
		if (takeString(command, QStringLiteral("tension_protocol"), value)) {
			properties.m_tension_protocol = value; other_changed = true;
		}
		if (takeString(command, QStringLiteral("wire_color"), value)) {
			properties.m_wire_color = value; other_changed = true;
		}
		if (takeString(command, QStringLiteral("wire_section"), value)) {
			properties.m_wire_section = value; other_changed = true;
		}
		if (command.contains(QStringLiteral("line_weight"))) {
			properties.cond_size = command.value(QStringLiteral("line_weight")).toDouble(1); other_changed = true;
		}
		if (takeString(command, QStringLiteral("bus"), value)) {
			properties.m_bus = value; other_changed = true;
		}
		if (takeString(command, QStringLiteral("cable"), value)) {
			properties.m_cable = value; other_changed = true;
		}
		if (command.contains(QStringLiteral("text_size"))) {
			properties.text_size = command.value(QStringLiteral("text_size")).toInt();
			other_changed = true;
		}

		if (other_changed)
		{
			QVariant old_value, new_value;
			old_value.setValue(conductor->properties());
			new_value.setValue(properties);
			auto *undo = new QPropertyUndoCommand(
						conductor, "properties", old_value, new_value);
			undo->setText(QObject::tr("Edit wire properties", "undo caption"));
			conductor->diagram()->undoStack().push(undo);
		}

			//A route, the way dragging the wire's segments sets one.
			//QElectroTech otherwise auto-routes every wire as an L whose
			//corner sits at the midpoint between the two terminals, so a
			//column of wires leaving for the same block puts every vertical
			//on the SAME x, stacked on top of one another. Being able to say
			//where the corners go is the only way to draw a dense folio
			//without the wires piling up.
		if (command.contains(QStringLiteral("path")))
		{
			QList<QPointF> points;
			const QJsonArray route = command.value(QStringLiteral("path")).toArray();
			for (const QJsonValue &value : route)
			{
				if (value.isArray())
				{
					const QJsonArray pair = value.toArray();
					if (pair.size() < 2) {
						error = QStringLiteral("path: a point given as an array needs two numbers");
						return false;
					}
					points << QPointF(pair.at(0).toDouble(), pair.at(1).toDouble());
				}
				else if (value.isObject())
				{
					const QJsonObject point = value.toObject();
					points << QPointF(point.value(QStringLiteral("x")).toDouble(),
							  point.value(QStringLiteral("y")).toDouble());
				}
				else
				{
					error = QStringLiteral("path: each point must be {x, y} or [x, y]");
					return false;
				}
			}

			const Qt::Corner corner = conductor->pathType();
			const ConductorProfile before = conductor->profile(corner);
			QString why;
			if (!conductor->setPathPoints(points, &why))
			{
				error = QStringLiteral("path: ") + why;
				return false;
			}
			const ConductorProfile after = conductor->profile(corner);
			auto *undo = new ChangeConductorCommand(
						conductor, before, after, corner);
			undo->setText(QObject::tr("Route a wire", "undo caption"));
			conductor->diagram()->undoStack().push(undo);
		}

		if (has_text)
		{
			ConductorAutoNumerotation can(conductor, conductor->diagram());
			can.applyText(text);
		}

		if (command.contains(QStringLiteral("show_text")))
		{
			const bool visible = command.value(QStringLiteral("show_text")).toBool();
			setConductorTextVisible(conductor, visible);
			for (Conductor *related : conductor->relatedPotentialConductors(true)) {
				setConductorTextVisible(related, visible);
			}
		}

			//QElectroTech parks each wire number at its own conductor's
			//midpoint, so wires sharing a path stack their texts on top of one
			//another and the numbers become unreadable exactly where the folio
			//is densest. Moving the text is the same operation as dragging it
			//in the editor, down to the undo command, and it sets the
			//moved-by-user flag so the text is not re-centred later.
		if (command.contains(QStringLiteral("text_x"))
				|| command.contains(QStringLiteral("text_y")))
		{
			if (ConductorTextItem *text_item = conductor->textItem())
			{
				const QPointF old_pos = text_item->pos();
				QPointF new_pos = old_pos;
				if (command.contains(QStringLiteral("text_x"))) {
					new_pos.setX(command.value(QStringLiteral("text_x")).toDouble());
				}
				if (command.contains(QStringLiteral("text_y"))) {
					new_pos.setY(command.value(QStringLiteral("text_y")).toDouble());
				}

				auto *move = new MoveConductorsTextsCommand(conductor->diagram());
				move->addTextMovement(text_item, old_pos, new_pos,
						      text_item->wasMovedByUser());
				text_item->forceMovedByUser(true);
				text_item->setPos(new_pos);
				conductor->diagram()->undoStack().push(move);
			}
			else
			{
				error = QStringLiteral("this wire has no text to place");
				return false;
			}
		}

			//A number on a vertical drop is drawn turned 270°; parallel drops
			//10 px apart then stack their numbers on top of each other. Setting
			//the angle by hand marks the text rotated-by-user, so the wire's
			//auto placement leaves the angle alone from now on.
		if (command.contains(QStringLiteral("text_rotation")))
		{
			if (ConductorTextItem *text_item = conductor->textItem())
			{
				const qreal angle = command.value(QStringLiteral("text_rotation")).toDouble();
				auto *undo = new QPropertyUndoCommand(
							text_item, "rotation",
							QVariant(text_item->rotation()), QVariant(angle));
				undo->setText(QObject::tr("Rotate wire text", "undo caption"));
				text_item->forceRotateByUser(true);
				conductor->diagram()->undoStack().push(undo);
			}
			else
			{
				error = QStringLiteral("this wire has no text to rotate");
				return false;
			}
		}

		result = conductorToJson(conductor);
		return true;
	}

		//Renumber the whole project (or some sheets) in one numbering
		//style: wirerenumber is the one engine, shared with the editor's
		//Renumber wires dialog. Without apply it only previews.
	if (action == QStringLiteral("renumber_wires"))
	{
		QETProject *project = resolveProject(command, error);
		if (!project) {
			return false;
		}
		QString key = QStringLiteral("potential");
		takeString(command, QStringLiteral("style"), key);
		wirerenumber::Style style = wirerenumber::preset(key);
		if (style.key.isEmpty())
		{
			QStringList keys;
			for (const auto &p : wirerenumber::presets()) keys << p.key;
			error = QStringLiteral("unknown style \"%1\"; one of %2").arg(key, keys.join(", "));
			return false;
		}
		QString text;
		if (takeString(command, QStringLiteral("pattern"), text)) {
			style.pattern = text;
			if (style.key == QLatin1String("io")) style.io_rules.clear();
		}
		if (takeString(command, QStringLiteral("fallback"), text)) {
			style.fallback = text;
		}
		QList<int> sheets;
		for (const QJsonValue &v : command.value(QStringLiteral("sheets")).toArray()) {
			sheets << v.toInt();
		}

		const wirerenumber::Plan plan = wirerenumber::plan(project, style, sheets);
		if (!plan.error.isEmpty()) {
			error = plan.error;
			return false;
		}
		QJsonArray rows;
		int changing = 0, kept = 0;
		for (const auto &change : plan.changes)
		{
			QJsonObject row;
			row[QStringLiteral("old")] = change.old_text;
			row[QStringLiteral("new")] = change.new_text;
			row[QStringLiteral("at")] = change.at;
			row[QStringLiteral("from")] = change.from;
			row[QStringLiteral("wires")] = change.conductors.size();
			if (!change.kept.isEmpty()) {
				row[QStringLiteral("kept")] = change.kept;
				++kept;
			} else if (change.new_text != change.old_text) {
				++changing;
			}
			rows << row;
		}
		result[QStringLiteral("style")] = style.key;
		result[QStringLiteral("pattern")] = style.pattern;
		result[QStringLiteral("potentials")] = plan.changes.size();
		result[QStringLiteral("changing")] = changing;
		result[QStringLiteral("kept")] = kept;
		result[QStringLiteral("duplicates")] = QJsonArray::fromStringList(plan.duplicates);
		result[QStringLiteral("changes")] = rows;
		if (command.value(QStringLiteral("apply")).toBool(false)) {
			result[QStringLiteral("applied")] = wirerenumber::apply(project, plan);
		}
		return true;
	}

		//Recount device tags in their current style (type code and format
		//kept), per type, in drawing order - symbolrenumber is the one
		//engine, shared with the editor's Renumber components dialog.
		//Without apply it only previews; apply is refused while any new
		//tag would collide with another device's.
	if (action == QStringLiteral("renumber_symbols"))
	{
		QETProject *project = resolveProject(command, error);
		if (!project) {
			return false;
		}
		QList<int> sheets, order;
		for (const QJsonValue &v : command.value(QStringLiteral("sheets")).toArray()) sheets << v.toInt();
		for (const QJsonValue &v : command.value(QStringLiteral("order")).toArray()) order << v.toInt();
		QStringList types;
		for (const QJsonValue &v : command.value(QStringLiteral("types")).toArray()) types << v.toString();
		QStringList keep;
		for (const QJsonValue &v : command.value(QStringLiteral("keep")).toArray()) keep << v.toString();

		const symbolrenumber::Plan plan = symbolrenumber::plan(project, sheets, order, types, keep);
		if (!plan.error.isEmpty()) {
			error = plan.error;
			return false;
		}
		QJsonArray rows;
		int changing = 0, kept = 0;
		for (const auto &device : plan.devices)
		{
			QJsonObject row;
			row[QStringLiteral("old")] = device.old_tag;
			row[QStringLiteral("new")] = device.new_tag;
			row[QStringLiteral("type")] = device.type;
			row[QStringLiteral("at")] = device.at;
			row[QStringLiteral("symbols")] = device.symbols.size();
			if (!device.mentioned.isEmpty()) {
				row[QStringLiteral("mentioned_in")] = QJsonArray::fromStringList(device.mentioned);
			}
			if (!device.kept.isEmpty()) {
				row[QStringLiteral("kept")] = device.kept;
				++kept;
			} else if (device.new_tag != device.old_tag) {
				++changing;
			}
			rows << row;
		}
		result[QStringLiteral("devices")] = plan.devices.size();
		result[QStringLiteral("changing")] = changing;
		result[QStringLiteral("kept")] = kept;
		result[QStringLiteral("duplicates")] = QJsonArray::fromStringList(plan.duplicates);
		result[QStringLiteral("changes")] = rows;
		if (command.value(QStringLiteral("apply")).toBool(false))
		{
			const int applied = symbolrenumber::apply(project, plan);
			if (applied < 0)
			{
				error = QStringLiteral("not applied: new tags collide with other devices (%1)")
						.arg(plan.duplicates.join(QStringLiteral(", ")));
				return false;
			}
			result[QStringLiteral("applied")] = applied;
		}
		return true;
	}

	if (action == QStringLiteral("autonum_wires"))
	{
		QETProject *project = resolveProject(command, error);
		if (!project) {
			return false;
		}

		QList<Diagram *> diagrams;
		if (command.contains(QStringLiteral("sheet")))
		{
			Diagram *diagram = resolveDiagram(command, error);
			if (!diagram) {
				return false;
			}
			diagrams << diagram;
		}
		else {
			diagrams = project->diagrams();
		}

			//A prefix asks for plain sequential numbering, which is what an AI
			//pass can offer on a project whose folios carry no numbering rule —
			//and the user configuring one in the GUI should not be a
			//precondition for getting wire numbers onto a finished drawing.
		QString prefix;
		const bool sequential = takeString(command, QStringLiteral("prefix"), prefix);
		int next = command.contains(QStringLiteral("start"))
				? command.value(QStringLiteral("start")).toInt()
				: 1;

		int numbered = 0;
		QSet<Conductor *> done;
		for (Diagram *diagram : diagrams)
		{
			if (!sequential && diagram->conductorsAutonumName().isEmpty())
			{
				error = QStringLiteral("sheet ")
						+ QString::number(project->folioIndex(diagram))
						+ QStringLiteral(" has no wire autonumbering rule selected"
								 " — pass a prefix to number sequentially instead");
				return false;
			}

			for (Conductor *conductor : diagram->conductors())
			{
					//One number per potential, not per drawn segment.
				if (done.contains(conductor)) {
					continue;
				}
				const QSet<Conductor *> potential =
						conductor->relatedPotentialConductors(true);
				done.unite(potential);
				done << conductor;

				ConductorAutoNumerotation can(conductor, diagram);
				if (sequential) {
					can.applyText(prefix + QString::number(next++));
				} else {
					can.renumber();
				}

					//The point of the pass is a number the user can read off
					//the folio, so show the text unless told otherwise.
				if (command.value(QStringLiteral("show_text")).toBool(true))
				{
					setConductorTextVisible(conductor, true);
					for (Conductor *related : potential) {
						setConductorTextVisible(related, true);
					}
				}
				++numbered;
			}
		}

		result[QStringLiteral("potentials_numbered")] = numbered;
		if (sequential) {
			result[QStringLiteral("next")] = next;
		}
		return true;
	}

	if (action == QStringLiteral("add_table"))
	{
		Diagram *diagram = resolveDiagram(command, error);
		if (!diagram) {
			return false;
		}

		const QString kind = command.value(QStringLiteral("kind")).toString(
					QStringLiteral("bom"));
		QString identifier, query;
		if (kind == QStringLiteral("bom"))
		{
			identifier = ElementQueryWidget::modelIdentifier();
			query = QStringLiteral(
					"SELECT label, designation, manufacturer,"
					" manufacturer_reference, position, folio"
					" FROM element_nomenclature_view ORDER BY label");
		}
		else if (kind == QStringLiteral("summary"))
		{
			identifier = SummaryQueryWidget::modelIdentifier();
			query = QStringLiteral(
					"SELECT title, author, folio, date"
					" FROM project_summary_view ORDER BY pos");
		}
		else if (kind == QStringLiteral("wirelist"))
		{
			identifier = QStringLiteral("wirelist");
			query = QStringLiteral(
					"SELECT wire, from_label, from_terminal, from_position,"
					" to_label, to_terminal, to_position, wire_section,"
					" wire_color, folio"
					" FROM conductor_wirelist_view ORDER BY wire");
		}
		else
		{
			error = QStringLiteral("unknown table kind: ") + kind
					+ QStringLiteral(" (bom, summary or wirelist)");
			return false;
		}

			//An explicit query wins — the three kinds above are only defaults.
		QString custom_query;
		if (takeString(command, QStringLiteral("query"), custom_query)
				&& !custom_query.isEmpty())
		{
			if (!isReadOnlyQuery(custom_query))
			{
				error = QStringLiteral("a table query must be a single SELECT");
				return false;
			}
			query = custom_query;
		}

			//The table reads the project database, so it has to be current
			//before the model runs its query.
		diagram->project()->dataBase()->updateDB();

		auto *model = new ProjectDBModel(diagram->project(), diagram->project());
		model->setIdentifier(identifier);
		model->setQuery(query);

			//Cell and header presentation, exactly the six values
			//QetGraphicsTableFactory sets from the GUI's add-table dialog.
			//Leaving them unset is not merely cosmetic: the model writes them
			//to the .qet on save, an unset alignment saves as an empty string,
			//and reading that back yields -1 — every text flag set at once,
			//Qt::TextDontPrint included. The reloaded table then draws its
			//grid and headers with every cell blank.
		const QFont table_font = QETApp::diagramTextsFont();
		const QString margins = QETUtils::marginsToString(QMargins(2, 0, 2, 0));
		model->setData(model->index(0, 0),
			       int(Qt::AlignLeft | Qt::AlignVCenter), Qt::TextAlignmentRole);
		model->setData(model->index(0, 0), table_font, Qt::FontRole);
		model->setData(model->index(0, 0), margins, Qt::UserRole + 1);
		model->setHeaderData(0, Qt::Horizontal,
				     int(Qt::AlignLeft | Qt::AlignVCenter), Qt::TextAlignmentRole);
		model->setHeaderData(0, Qt::Horizontal, table_font, Qt::FontRole);
		model->setHeaderData(0, Qt::Horizontal, margins, Qt::UserRole + 1);

		auto *table = new QetGraphicsTableItem();
		table->setModel(model);
		QString name;
		if (takeString(command, QStringLiteral("name"), name) && !name.isEmpty()) {
			table->setTableName(name);
		}

		const QPointF pos(command.value(QStringLiteral("x")).toDouble(50),
				  command.value(QStringLiteral("y")).toDouble(50));
		diagram->undoStack().push(
					new AddGraphicsObjectCommand(table, diagram, pos));

		const bool adjust = command.value(QStringLiteral("adjust_to_sheet")).toBool(false);
		if (adjust) {
			QetGraphicsTableItem::adjustTableToFolio(table);
		}

			//Columns default to a width that clips "Manufacturer" and
			//"Sheet number" down to stubs. A table whose own headers are
			//unreadable is not a deliverable, so widen it to the size at which
			//nothing clips, unless the caller says otherwise. Only ever grows:
			//a caller that asked for a wider table keeps it.
		if (command.value(QStringLiteral("fit_columns")).toBool(true)) {
				//setSize() clamps up to minimumSize() — which already accounts
				//for both header and cell text — and redistributes the columns
				//on the way through. Without it every column keeps the same
				//default width, so "Manufacturer" and "Sheet number" are cut to
				//stubs while narrow columns waste the space they needed.
			table->setSize(table->size());
		}

			//A wire list is routinely longer than one folio. Spilling the
			//remainder onto continuation folios is what the GUI's own table
			//dialog does, and a table the user has to resize by hand is not a
			//finished deliverable.
		QJsonArray folios;
		folios << diagram->project()->folioIndex(diagram);
		if (command.value(QStringLiteral("paginate")).toBool(false)
				&& table->displayNRow() > 0
				&& model->rowCount() > table->displayNRow())
		{
			QETProject *project = diagram->project();
			int displayed = table->displayNRow();
			QetGraphicsTableItem *previous = table;
			Diagram *current = diagram;
			int number = 2;

			table->setTableName(table->tableName() + QStringLiteral(" 1"));
			while (displayed < model->rowCount())
			{
				current = project->addNewDiagram(project->folioIndex(current) + 1);
				if (!current) {
					break;
				}

				auto *next = new QetGraphicsTableItem();
				next->setPreviousTable(previous);
				next->setTableName(table->tableName() + QStringLiteral(" %1").arg(number));
				current->undoStack().push(
							new AddGraphicsObjectCommand(next, current, pos));
				if (adjust) {
					QetGraphicsTableItem::adjustTableToFolio(next);
				}
				if (command.value(QStringLiteral("fit_columns")).toBool(true)) {
					next->setSize(next->size());
				}

				if (next->displayNRow() <= 0)
				{
						//No progress is possible — stop rather than spin.
					break;
				}
				displayed += next->displayNRow();
				previous = next;
				folios << project->folioIndex(current);
				++number;
			}
		}

		result[QStringLiteral("kind")] = kind;
		result[QStringLiteral("query")] = query;
		result[QStringLiteral("rows")] = model->rowCount();
		result[QStringLiteral("columns")] = model->columnCount();
		result[QStringLiteral("displayed_rows")] = table->displayNRow();
		result[QStringLiteral("sheet")] = diagram->project()->folioIndex(diagram);
		result[QStringLiteral("sheets")] = folios;
		result[QStringLiteral("x")] = pos.x();
		result[QStringLiteral("y")] = pos.y();
		return true;
	}

	if (action == QStringLiteral("check_sheet"))
	{
		QETProject *project = resolveProject(command, error);
		if (!project) {
			return false;
		}
		QList<Diagram *> diagrams;
		if (command.contains(QStringLiteral("sheet")))
		{
			Diagram *diagram = resolveDiagram(command, error);
			if (!diagram) {
				return false;
			}
			diagrams << diagram;
		}
		else {
			diagrams = project->diagrams();
		}

		QSet<QString> wanted;
		for (const QJsonValue &value : command.value(QStringLiteral("checks")).toArray()) {
			wanted << value.toString();
		}
		const auto runs = [&wanted](const char *name) {
			return wanted.isEmpty() || wanted.contains(QString::fromLatin1(name));
		};
		const int limit = command.contains(QStringLiteral("limit"))
				? command.value(QStringLiteral("limit")).toInt(200) : 200;
			//How much of the smaller symbol has to be covered before an
			//overlap counts, and the smallest intersection that counts as
			//two texts colliding. Both exist so the tool reports defects
			//rather than the normal clearances of a tight drawing.
		const qreal overlap_ratio = command.contains(QStringLiteral("overlap_ratio"))
				? command.value(QStringLiteral("overlap_ratio")).toDouble(0.4) : 0.4;
		const qreal text_margin = command.contains(QStringLiteral("text_margin"))
				? command.value(QStringLiteral("text_margin")).toDouble(2.0) : 2.0;
		const qreal wire_margin = command.contains(QStringLiteral("wire_margin"))
				? command.value(QStringLiteral("wire_margin")).toDouble(1.0) : 1.0;
			//The potential names the hookup rule knows. Two names are
			//deliberately NOT in the default list, both learned the hard way
			//on this drawing: a bare "N", because circular connectors letter
			//their contacts A..Z and every N contact on an MS connector would
			//report as an unfed neutral; and bare digits like "24", because
			//contact 24 of a relay's 23-24 pair is not the 24 V rail. A
			//drawing with its own vocabulary passes its own list.
		QSet<QString> potentials;
		if (command.contains(QStringLiteral("potentials")))
		{
			for (const QJsonValue &value :
			     command.value(QStringLiteral("potentials")).toArray()) {
				potentials << normalizedPotential(value.toString());
			}
		}
		else
		{
			for (const char *name : {"24V", "0V", "GND", "PE",
						 "US", "UM", "A1", "A2",
						 "L1", "L2", "L3", "V+", "V-"}) {
				potentials << normalizedPotential(QString::fromLatin1(name));
			}
		}
		const qreal max_run = command.contains(QStringLiteral("max_run"))
				? command.value(QStringLiteral("max_run")).toDouble(300.0) : 300.0;

		QJsonArray findings;
		QHash<QString, int> counts;
		int total = 0;
		const auto note = [&](const char *check, const char *severity,
				      Diagram *diagram, const QString &detail,
				      QJsonObject extra)
		{
			counts[QString::fromLatin1(check)] += 1;
			total += 1;
			if (findings.size() >= limit) {
				return;
			}
			extra[QStringLiteral("check")] = QString::fromLatin1(check);
			extra[QStringLiteral("severity")] = QString::fromLatin1(severity);
			extra[QStringLiteral("sheet")] = project->folioIndex(diagram);
			extra[QStringLiteral("detail")] = detail;
			findings << extra;
		};

		for (Diagram *diagram : diagrams)
		{
			const QList<Element *> elements = diagram->elements();
			const QList<Conductor *> conductors = diagram->conductors();

				//A wire that runs across a symbol breaks the drafting rule
				//this channel was built to keep. The symbols the wire docks
				//to are skipped: its own terminals sit on their bounding
				//rects, so every wire would report against its two ends.
			if (runs("wire_over_symbol"))
			{
				for (Conductor *conductor : conductors)
				{
					Element *first = conductor->terminal1
							? conductor->terminal1->parentElement() : nullptr;
					Element *second = conductor->terminal2
							? conductor->terminal2->parentElement() : nullptr;
					const QList<QPolygonF> polygons =
							conductor->path().toSubpathPolygons();
					for (Element *element : elements)
					{
						if (element == first || element == second) {
							continue;
						}
							//Inset the footprint before testing. A terminal
							//docks ON the symbol's boundary and QET routes
							//orthogonally along grid lines, so wires graze
							//these rectangles constantly: on a real drawing
							//142 of 143 raw hits were a wire running exactly
							//along an edge. A violation is one that gets
							//INSIDE the symbol.
						const QRectF rect = element->sceneBoundingRect()
								.adjusted(wire_margin, wire_margin,
									  -wire_margin, -wire_margin);
						if (rect.width() <= 0 || rect.height() <= 0) {
							continue;
						}
						bool crossed = false;
						for (const QPolygonF &polygon : polygons)
						{
							for (int i = 1 ; i < polygon.size() && !crossed ; ++i)
							{
								const QLineF segment(
										conductor->mapToScene(polygon.at(i - 1)),
										conductor->mapToScene(polygon.at(i)));
								crossed = segmentCrossesRect(segment, rect);
							}
							if (crossed) {
								break;
							}
						}
						if (!crossed) {
							continue;
						}
						QJsonObject extra;
						extra[QStringLiteral("wire")] =
								projectDataBase::conductorUuid(conductor);
						extra[QStringLiteral("wire_text")] =
								conductor->properties().text;
						extra[QStringLiteral("symbol")] = element->uuid().toString();
						extra[QStringLiteral("symbol_label")] = element->actualLabel();
						note("wire_over_symbol", "error", diagram,
						     QStringLiteral("wire %1 runs over %2")
						     .arg(wireName(conductor), symbolName(element)),
						     extra);
					}
				}
			}

			if (runs("symbol_overlap"))
			{
				for (int i = 0 ; i < elements.size() ; ++i)
				{
					for (int j = i + 1 ; j < elements.size() ; ++j)
					{
						const QRectF a = elements.at(i)->sceneBoundingRect();
						const QRectF b = elements.at(j)->sceneBoundingRect();
						if (!a.intersects(b)) {
							continue;
						}
							//A symbol's rectangle includes its terminal stubs
							//and whatever margin its definition carries, so
							//neighbours in a staggered row clip each other by
							//a fifth of their box while nothing actually
							//touches on the sheet. Only a deep overlap is a
							//defect: measure it against the smaller symbol.
						const QRectF shared = a.intersected(b);
						const qreal smaller = std::min(a.width() * a.height(),
									       b.width() * b.height());
						const qreal ratio = smaller > 0
								? (shared.width() * shared.height()) / smaller : 0;
						if (ratio < overlap_ratio) {
							continue;
						}
						QJsonObject extra;
						extra[QStringLiteral("overlap_fraction")] =
								qRound(ratio * 100) / 100.0;
						extra[QStringLiteral("symbol")] = elements.at(i)->uuid().toString();
						extra[QStringLiteral("symbol_label")] = elements.at(i)->actualLabel();
						extra[QStringLiteral("other_symbol")] = elements.at(j)->uuid().toString();
						extra[QStringLiteral("other_symbol_label")] = elements.at(j)->actualLabel();
						note("symbol_overlap", "error", diagram,
						     QStringLiteral("%1 and %2 overlap")
						     .arg(symbolName(elements.at(i)), symbolName(elements.at(j))),
						     extra);
					}
				}
			}

				//Every visible text on the sheet, with what owns it, so a
				//collision names the label rather than a rectangle.
			QList<TextBox> texts;
			if (runs("text_overlap") || runs("text_over_symbol"))
			{
				for (Element *element : elements)
				{
					for (DynamicElementTextItem *text : element->dynamicTextItems())
					{
						if (!text->isVisible() || text->toPlainText().isEmpty()) {
							continue;
						}
						texts << TextBox{text->sceneBoundingRect(),
								 QStringLiteral("%1 %2")
								 .arg(symbolName(element),
								      text->toPlainText()),
								 element};
					}
				}
				for (IndependentTextItem *text : sheetTexts(diagram))
				{
					if (!text->isVisible() || text->toPlainText().isEmpty()) {
						continue;
					}
					texts << TextBox{text->sceneBoundingRect(),
							 QStringLiteral("text \"%1\"")
							 .arg(text->toPlainText()),
							 nullptr};
				}
				for (Conductor *conductor : conductors)
				{
					ConductorTextItem *text = conductor->textItem();
					if (!text || !text->isVisible() || text->toPlainText().isEmpty()) {
						continue;
					}
					texts << TextBox{text->sceneBoundingRect(),
							 QStringLiteral("wire number %1")
							 .arg(text->toPlainText()),
							 nullptr};
				}
			}

			if (runs("text_overlap"))
			{
				for (int i = 0 ; i < texts.size() ; ++i)
				{
					for (int j = i + 1 ; j < texts.size() ; ++j)
					{
						const QRectF shared =
								texts.at(i).rect.intersected(texts.at(j).rect);
						if (shared.width() < text_margin
								|| shared.height() < text_margin) {
							continue;
						}
						QJsonObject extra;
						extra[QStringLiteral("text")] = texts.at(i).owner;
						extra[QStringLiteral("other_text")] = texts.at(j).owner;
						note("text_overlap", "warning", diagram,
						     QStringLiteral("%1 overlaps %2")
						     .arg(texts.at(i).owner, texts.at(j).owner),
						     extra);
					}
				}
			}

			if (runs("text_over_symbol"))
			{
				for (const TextBox &text : texts)
				{
					for (Element *element : elements)
					{
							//A symbol's own label is allowed to sit on it:
							//that is where the symbol definition put it.
						if (text.owner_element == element) {
							continue;
						}
						const QRectF shared =
								text.rect.intersected(element->sceneBoundingRect());
						if (shared.width() < text_margin
								|| shared.height() < text_margin) {
							continue;
						}
						QJsonObject extra;
						extra[QStringLiteral("text")] = text.owner;
						extra[QStringLiteral("symbol")] = element->uuid().toString();
						extra[QStringLiteral("symbol_label")] = element->actualLabel();
						note("text_over_symbol", "warning", diagram,
						     QStringLiteral("%1 sits on %2")
						     .arg(text.owner, symbolName(element)),
						     extra);
					}
				}
			}

				//A picture is placed over a drawing, so what it lands on
				//matters: a note it covers is still legible (texts draw
				//above images) but is now unreadable against a photograph,
				//and two pictures overlapping is always a mistake. Symbols
				//are left out — a symbol annotating a picture is a normal
				//thing to draw.
			if (runs("image_collision"))
			{
				const QList<DiagramImageItem *> images = sheetImages(diagram);
				for (int i = 0 ; i < images.size() ; ++i)
				{
					const QRectF box = images.at(i)->sceneBoundingRect();
					for (int j = i + 1 ; j < images.size() ; ++j)
					{
						const QRectF shared = box.intersected(images.at(j)->sceneBoundingRect());
						if (shared.width() < text_margin || shared.height() < text_margin) {
							continue;
						}
						QJsonObject extra;
						extra[QStringLiteral("image")] = i;
						extra[QStringLiteral("other_image")] = j;
						note("image_collision", "warning", diagram,
						     QStringLiteral("picture %1 and picture %2 overlap")
						     .arg(i).arg(j), extra);
					}
					for (IndependentTextItem *text : sheetTexts(diagram))
					{
						if (!text->isVisible() || text->toPlainText().isEmpty()) {
							continue;
						}
						const QRectF shared = box.intersected(text->sceneBoundingRect());
						if (shared.width() < text_margin || shared.height() < text_margin) {
							continue;
						}
						QJsonObject extra;
						extra[QStringLiteral("image")] = i;
						extra[QStringLiteral("text")] = text->toPlainText();
						extra[QStringLiteral("text_on_top")] =
								text->zValue() > images.at(i)->zValue();
						note("image_collision", "warning", diagram,
						     QStringLiteral("picture %1 covers the note \"%2\"")
						     .arg(i).arg(text->toPlainText().left(40)), extra);
					}
				}
			}

				//A wire with no number AND no function is the signature of
				//one nothing drew on purpose — QET's automatic wire creation
				//makes exactly these when a symbol is moved.
			if (runs("wire_without_number"))
			{
				for (Conductor *conductor : conductors)
				{
					const ConductorProperties properties = conductor->properties();
					if (!properties.text.trimmed().isEmpty()) {
						continue;
					}
						//A rail is a chain of junction dots and its segments
						//carry no number on purpose — the rail IS the strip.
						//What is NOT normal is an anonymous wire between two
						//NAMED devices: that is what automatic wire creation
						//makes when a symbol is moved, and one of those put a
						//24 V feed onto an RS-485 pin on a real drawing,
						//unnumbered and unnoticed. Both ends named is the
						//signal; an empty number on its own is only a warning.
					Element *first = conductor->terminal1
							? conductor->terminal1->parentElement() : nullptr;
					Element *second = conductor->terminal2
							? conductor->terminal2->parentElement() : nullptr;
					const bool between_devices = first && second
							&& !first->actualLabel().isEmpty()
							&& !second->actualLabel().isEmpty();
					const bool anonymous = between_devices
							&& properties.m_function.trimmed().isEmpty();
					QJsonObject extra;
					extra[QStringLiteral("wire")] =
							projectDataBase::conductorUuid(conductor);
					extra[QStringLiteral("function")] = properties.m_function;
					extra[QStringLiteral("between_named_symbols")] = between_devices;
					extra[QStringLiteral("looks_auto_created")] = anonymous;
					note("wire_without_number", anonymous ? "error" : "warning", diagram,
					     QStringLiteral("wire %1 has no number%2")
					     .arg(wireName(conductor),
						  anonymous ? QStringLiteral(" and no function, between two named symbols — nothing drew this on purpose")
							    : QString()),
					     extra);
				}
			}

				//THE HOOKUP RULE. A pin that takes a named potential takes it
				//from its OWN sheet-reference arrow, on its own row: one
				//straight wire, the potential's name sitting on it. Never a
				//rail dragged past a row of pins, never a run from wherever
				//the supply happens to sit. The standard is an
				//arrow, 50 units, "24V" on the wire, into the pin's
				//+24V — and the reason is that the feed then reads
				//at the pin, with no route to trace to find out what is on it.
			if (runs("potential_feed"))
			{
				for (Element *element : elements)
				{
					if (isReportArrow(element)) {
						continue;
					}
					const QString symbol_potential =
							potentialOfSymbol(element->actualLabel());
						//A strip TAGGED for a potential — TB24, TB0V, TBPE —
						//is the distribution point, not eight pins each
						//wanting their own feed: the potential arrives ONCE
						//and the positions hand it out. TB24 on the drawing
						//that set the rule has its arrow at position 1 and
						//nowhere else. So judge a strip as a whole, and only
						//once every position has been looked at.
					const bool whole_symbol = potentials.contains(symbol_potential);
					bool strip_arrowed = false;
					bool strip_wired = false;
					QStringList strip_sources;
					for (Terminal *terminal : element->terminals())
					{
						if (!terminal) {
							continue;
						}
						const QString own = normalizedPotential(terminal->name());
						const QString potential = potentials.contains(own)
								? own : QString();
						if (potential.isEmpty())
						{
							if (!whole_symbol) {
								continue;
							}
							for (Conductor *conductor : terminal->conductors())
							{
								strip_wired = true;
								Terminal *other = otherEnd(conductor, terminal);
								Element *parent = other ? other->parentElement() : nullptr;
								if (isReportArrow(parent)) {
									strip_arrowed = true;
								} else if (parent) {
									strip_sources << symbolName(parent);
								}
							}
							continue;
						}
						QJsonObject extra;
						extra[QStringLiteral("symbol")] = element->uuid().toString();
						extra[QStringLiteral("symbol_label")] = element->actualLabel();
						extra[QStringLiteral("terminal")] = terminal->name();
						extra[QStringLiteral("potential")] = potential;
						extra[QStringLiteral("position")] =
								diagram->convertPosition(element->scenePos()).toString();

						const QList<Conductor *> docked = terminal->conductors();
						if (docked.isEmpty())
						{
								//Nothing feeds it yet. On a drawing still
								//being built that is work to come, not a
								//defect — a warning, so a half-wired sheet
								//does not drown the real violations.
							extra[QStringLiteral("issue")] = QStringLiteral("no_feed");
							note("potential_feed", "warning", diagram,
							     QStringLiteral("%1 %2 takes %3 and nothing feeds it")
							     .arg(symbolName(element), terminal->name(), potential),
							     extra);
							continue;
						}
						Conductor *stub = nullptr;
						QStringList sources;
						for (Conductor *conductor : docked)
						{
							Terminal *other = otherEnd(conductor, terminal);
							Element *parent = other ? other->parentElement() : nullptr;
							if (isReportArrow(parent)) {
								stub = conductor;
								break;
							}
							if (parent) {
								sources << symbolName(parent);
							}
						}
						if (!stub)
						{
							extra[QStringLiteral("issue")] = QStringLiteral("not_from_arrow");
							extra[QStringLiteral("fed_by")] = sources.join(QStringLiteral(", "));
							note("potential_feed", "error", diagram,
							     QStringLiteral("%1 %2 takes %3 from %4 rather than from its own sheet-reference arrow")
							     .arg(symbolName(element), terminal->name(), potential,
								  sources.isEmpty() ? QStringLiteral("a wire")
										    : sources.join(QStringLiteral(", "))),
							     extra);
							continue;
						}
						extra[QStringLiteral("wire")] =
								projectDataBase::conductorUuid(stub);
						extra[QStringLiteral("length")] = qRound(conductorLength(stub));
						if (!isStraightRun(stub))
						{
							extra[QStringLiteral("issue")] = QStringLiteral("stub_not_straight");
							note("potential_feed", "warning", diagram,
							     QStringLiteral("the %1 feed to %2 %3 turns a corner — the stub runs straight on the pin's own row")
							     .arg(potential, symbolName(element), terminal->name()),
							     extra);
						}
						if (stub->properties().text.trimmed().isEmpty())
						{
							extra[QStringLiteral("issue")] = QStringLiteral("stub_unnamed");
							note("potential_feed", "warning", diagram,
							     QStringLiteral("the %1 feed to %2 %3 carries no name on the wire")
							     .arg(potential, symbolName(element), terminal->name()),
							     extra);
						}
					}
						//The strip's verdict, once, now every position has
						//been seen. An arrow anywhere on it is the feed.
					if (whole_symbol && !strip_arrowed)
					{
						strip_sources.removeDuplicates();
						QJsonObject extra;
						extra[QStringLiteral("symbol")] = element->uuid().toString();
						extra[QStringLiteral("symbol_label")] = element->actualLabel();
						extra[QStringLiteral("potential")] = symbol_potential;
						extra[QStringLiteral("position")] =
								diagram->convertPosition(element->scenePos()).toString();
						extra[QStringLiteral("fed_by")] =
								strip_sources.join(QStringLiteral(", "));
						extra[QStringLiteral("issue")] = strip_wired
								? QStringLiteral("not_from_arrow")
								: QStringLiteral("no_feed");
						note("potential_feed", strip_wired ? "error" : "warning", diagram,
						     strip_wired
						     ? QStringLiteral("%1 carries %2 and takes it from %3 rather than from its own sheet-reference arrow")
						       .arg(symbolName(element), symbol_potential,
							    strip_sources.isEmpty() ? QStringLiteral("a wire")
										    : strip_sources.join(QStringLiteral(", ")))
						     : QStringLiteral("%1 carries %2 and nothing feeds the strip")
						       .arg(symbolName(element), symbol_potential),
						     extra);
					}
				}
			}

				//A run long enough to cross the sheet is a run you have to
				//trace with a finger, and it is the wire that ends up drawn
				//over something. Past max_run the connection belongs on a
				//linked arrow pair, which reads at both ends without the line
				//between them. A wire already on an arrow is the answer, not
				//the problem, so it is left alone however long it is.
			if (runs("long_run_not_arrowed"))
			{
				for (Conductor *conductor : conductors)
				{
					Element *first = conductor->terminal1
							? conductor->terminal1->parentElement() : nullptr;
					Element *second = conductor->terminal2
							? conductor->terminal2->parentElement() : nullptr;
					if (isReportArrow(first) || isReportArrow(second)) {
						continue;
					}
					const qreal length = conductorLength(conductor);
					if (length <= max_run) {
						continue;
					}
					QJsonObject extra;
					extra[QStringLiteral("wire")] =
							projectDataBase::conductorUuid(conductor);
					extra[QStringLiteral("length")] = qRound(length);
					extra[QStringLiteral("max_run")] = qRound(max_run);
					note("long_run_not_arrowed", "warning", diagram,
					     QStringLiteral("wire %1 runs %2 units — past %3 the connection belongs on a linked arrow pair, not a line across the sheet")
					     .arg(wireName(conductor))
					     .arg(qRound(length)).arg(qRound(max_run)),
					     extra);
				}
			}

				//An arrow linked to nothing is a dead end: the potential
				//stops at the arrowhead and no cross reference carries it to
				//the sheet that continues it. Link the pair BEFORE drawing
				//either stub — link_symbols refuses once a wire is on them.
			if (runs("arrow_unlinked"))
			{
				for (Element *element : elements)
				{
					if (!isReportArrow(element)
					    || !element->linkedElements().isEmpty()) {
						continue;
					}
					QJsonObject extra;
					extra[QStringLiteral("symbol")] = element->uuid().toString();
					extra[QStringLiteral("symbol_label")] = element->actualLabel();
					extra[QStringLiteral("link_type")] = element->linkTypeToString();
					extra[QStringLiteral("position")] =
							diagram->convertPosition(element->scenePos()).toString();
					QStringList carried;
					for (Terminal *terminal : element->terminals())
					{
						if (!terminal) {
							continue;
						}
						for (Conductor *conductor : terminal->conductors())
						{
							const QString text = conductor->properties().text.trimmed();
							if (!text.isEmpty()) {
								carried << text;
							}
						}
					}
					extra[QStringLiteral("carries")] = carried.join(QStringLiteral(", "));
					note("arrow_unlinked", "error", diagram,
					     QStringLiteral("sheet reference at %1 carrying %2 is linked to nothing — the potential stops here")
					     .arg(diagram->convertPosition(element->scenePos()).toString(),
						  carried.isEmpty() ? QStringLiteral("no named wire")
								    : carried.join(QStringLiteral(", "))),
					     extra);
				}
			}
		}

		QJsonObject count_object;
		for (auto it = counts.constBegin() ; it != counts.constEnd() ; ++it) {
			count_object[it.key()] = it.value();
		}
		QJsonArray sheet_array;
		for (Diagram *diagram : diagrams) {
			sheet_array << project->folioIndex(diagram);
		}
		result[QStringLiteral("sheets")] = sheet_array;
		result[QStringLiteral("counts")] = count_object;
		result[QStringLiteral("finding_count")] = total;
		result[QStringLiteral("findings")] = findings;
		result[QStringLiteral("truncated")] = total > findings.size();
		return true;
	}

	if (action == QStringLiteral("undo") || action == QStringLiteral("redo"))
	{
		QETProject *project = resolveProject(command, error);
		if (!project) {
			return false;
		}
		QUndoStack *stack = project->undoStack();
		const bool undoing = action == QStringLiteral("undo");
		int steps = command.contains(QStringLiteral("steps"))
				? command.value(QStringLiteral("steps")).toInt(1) : 1;
		if (steps < 1)
		{
			error = QStringLiteral("steps must be 1 or more");
			return false;
		}
		if (undoing ? !stack->canUndo() : !stack->canRedo())
		{
			error = undoing
					? QStringLiteral("nothing left to undo in this project")
					: QStringLiteral("nothing to redo in this project");
			return false;
		}

		QJsonArray done;
		while (steps-- > 0)
		{
			if (undoing)
			{
				if (!stack->canUndo()) {
					break;
				}
				done << stack->undoText();
				stack->undo();
			}
			else
			{
				if (!stack->canRedo()) {
					break;
				}
				done << stack->redoText();
				stack->redo();
			}
		}
		result[undoing ? QStringLiteral("undone") : QStringLiteral("redone")] = done;
		result[QStringLiteral("steps")] = done.size();
		result[QStringLiteral("index")] = stack->index();
		result[QStringLiteral("count")] = stack->count();
		result[QStringLiteral("can_undo")] = stack->canUndo();
		result[QStringLiteral("can_redo")] = stack->canRedo();
		if (stack->canUndo()) {
			result[QStringLiteral("next_undo")] = stack->undoText();
		}
		if (stack->canRedo()) {
			result[QStringLiteral("next_redo")] = stack->redoText();
		}
		return true;
	}

		//The editor's own log (main.cpp's message handler writes one file a
		//day under the data dir). Warnings that used to be modal boxes, such
		//as a table that cannot show all its rows, land here instead.
	if (action == QStringLiteral("read_log"))
	{
		QString day = QDate::currentDate().toString(QStringLiteral("yyyyMMdd"));
		takeString(command, QStringLiteral("date"), day);
		if (!QRegularExpression(QStringLiteral("^\\d{8}$")).match(day).hasMatch())
		{
			error = QStringLiteral("date must be yyyyMMdd");
			return false;
		}
		QString contains;
		takeString(command, QStringLiteral("contains"), contains);
		const int max_lines = qBound(1, command.value(QStringLiteral("lines")).toInt(100), 2000);

		const QString path = QETApp::dataDir() + QStringLiteral("/") + day + QStringLiteral(".log");
		QFile file(path);
		if (!file.open(QIODevice::ReadOnly | QIODevice::Text))
		{
			error = QStringLiteral("no log for %1 (%2)").arg(day, path);
			return false;
		}
		QStringList kept;
		int total = 0;
		while (!file.atEnd())
		{
			const QString line = QString::fromUtf8(file.readLine()).trimmed();
			if (line.isEmpty()
				|| (!contains.isEmpty() && !line.contains(contains, Qt::CaseInsensitive))) {
				continue;
			}
			++total;
			kept << line;
			if (kept.size() > max_lines) {
				kept.removeFirst();
			}
		}
		result[QStringLiteral("path")] = path;
		result[QStringLiteral("matching")] = total;
		result[QStringLiteral("returned")] = kept.size();
		result[QStringLiteral("lines")] = QJsonArray::fromStringList(kept);
		return true;
	}

	if (action == QStringLiteral("undo_history"))
	{
		QETProject *project = resolveProject(command, error);
		if (!project) {
			return false;
		}
		QUndoStack *stack = project->undoStack();
		QJsonArray commands;
		for (int i = 0 ; i < stack->count() ; ++i)
		{
			QJsonObject entry;
			entry[QStringLiteral("position")] = i + 1;
			entry[QStringLiteral("text")] = stack->text(i);
				//Everything at or past the stack index has been undone and
				//is waiting to be redone.
			entry[QStringLiteral("undone")] = i >= stack->index();
			commands << entry;
		}
		result[QStringLiteral("count")] = stack->count();
		result[QStringLiteral("index")] = stack->index();
		result[QStringLiteral("clean")] = stack->isClean();
		result[QStringLiteral("commands")] = commands;
		if (stack->canUndo()) {
			result[QStringLiteral("next_undo")] = stack->undoText();
		}
		if (stack->canRedo()) {
			result[QStringLiteral("next_redo")] = stack->redoText();
		}
		return true;
	}

	if (action == QStringLiteral("render_sheet"))
	{
		Diagram *diagram = resolveDiagram(command, error);
		if (!diagram) {
			return false;
		}

			//Without a path the image comes back inline (png_base64), which is
			//what an MCP client wants: the picture in the reply, not a file
			//to go and fetch.
		QString path;
		takeString(command, QStringLiteral("path"), path);

			//The folio's own size is the sane default: it is what the user is
			//looking at. scale exists because a 1:1 png of an A3 folio is not
			//always legible once something else resamples it.
		const QSize natural = diagram->imageSize();
		const double scale = command.value(QStringLiteral("scale")).toDouble(1.0);
		int width = command.contains(QStringLiteral("width"))
				? command.value(QStringLiteral("width")).toInt()
				: qRound(natural.width() * scale);
		int height = command.contains(QStringLiteral("height"))
				? command.value(QStringLiteral("height")).toInt()
				: qRound(natural.height() * scale);
		if (width <= 0 || height <= 0)
		{
			error = QStringLiteral("the sheet has no renderable size");
			return false;
		}

		QImage image(width, height, QImage::Format_RGB32);
		image.fill(Qt::white);

			//Render what File > Print / Export would print: ExportProperties'
			//defaults hide the grid and the red/blue terminal marks the editor
			//draws on every unconnected pin. The editor's own display state
			//is restored afterwards. grid / terminals opt back in — the marks
			//are the quickest way to see which pins are still unwired.
		ExportProperties print_look;
		print_look.draw_grid = command.value(QStringLiteral("grid")).toBool(false);
		print_look.draw_terminals = command.value(QStringLiteral("terminals")).toBool(false);
		const ExportProperties editor_look = diagram->applyProperties(print_look);
		diagram->toPaintDevice(image, width, height, Qt::KeepAspectRatio);
		diagram->applyProperties(editor_look);

		if (path.isEmpty()) {
			putPngBase64(image, result);
		}
		else if (!image.save(path))
		{
			error = QStringLiteral("could not write the image to ") + path;
			return false;
		}
		else {
			result[QStringLiteral("path")] = path;
		}

		result[QStringLiteral("width")] = width;
		result[QStringLiteral("height")] = height;
		result[QStringLiteral("sheet")] = diagram->project()
				? diagram->project()->folioIndex(diagram) : -1;
		result[QStringLiteral("symbol_count")] = diagram->elements().size();
		result[QStringLiteral("wire_count")] = diagram->conductors().size();
		return true;
	}

		//A sheet cannot otherwise be removed over this channel, so any
		//experiment that spills continuation sheets - add_table with
		//paginate is the usual one - litters the project permanently.
		//This is the editor's own Delete-folio, and like it the removal is
		//NOT undoable, so a sheet holding anything is refused unless the
		//caller says force.
	if (action == QStringLiteral("delete_sheet"))
	{
		QETProject *project = resolveProject(command, error);
		if (!project) {
			return false;
		}
		Diagram *diagram = resolveDiagram(command, error);
		if (!diagram) {
			return false;
		}
		if (project->diagrams().size() <= 1)
		{
			error = QStringLiteral("a project must keep at least one sheet");
			return false;
		}

		const int symbols = diagram->elements().size();
		const int wires = diagram->conductors().size();
		const bool force = command.value(QStringLiteral("force")).toBool(false);
		if (!force && (symbols || wires))
		{
			error = QStringLiteral("sheet holds %1 symbol(s) and %2 wire(s); "
					       "deleting it cannot be undone - pass force "
					       "to delete it anyway")
					.arg(symbols).arg(wires);
			return false;
		}

		ProjectView *project_view = projectViewFor(project);
		if (!project_view)
		{
			error = QStringLiteral("no editor shows this project");
			return false;
		}

		const int index = project->diagrams().indexOf(diagram);
		const QString title = diagram->title();
		project_view->removeDiagram(diagram, true);

		result[QStringLiteral("deleted")] = index;
		result[QStringLiteral("title")] = title;
		result[QStringLiteral("remaining")] = project->diagrams().size();
		return true;
	}

		//Reorder sheets the way dragging a tab does: through the view, so
		//the tabs and the project's sheet list stay in step, and the same
		//tabMoved() path refreshes every sheet-number text. Not undoable,
		//like the editor's own tab move.
	if (action == QStringLiteral("move_sheet"))
	{
		QETProject *project = resolveProject(command, error);
		if (!project) {
			return false;
		}
		Diagram *diagram = resolveDiagram(command, error);
		if (!diagram) {
			return false;
		}
		if (!command.contains(QStringLiteral("to")))
		{
			error = QStringLiteral("move_sheet needs to (the new 0-based index)");
			return false;
		}
		const int from = project->diagrams().indexOf(diagram);
		const int to = command.value(QStringLiteral("to")).toInt(-1);
		if (to < 0 || to >= project->diagrams().size())
		{
			error = QStringLiteral("to %1 is outside 0..%2")
					.arg(to).arg(project->diagrams().size() - 1);
			return false;
		}
		ProjectView *project_view = projectViewFor(project);
		if (!project_view)
		{
			error = QStringLiteral("no editor shows this project");
			return false;
		}
		if (!project_view->moveDiagram(diagram, to)
		    || project->diagrams().indexOf(diagram) != to)
		{
			error = QStringLiteral("the sheet did not move to %1").arg(to);
			return false;
		}
		result = folioToJson(diagram);
		result[QStringLiteral("from")] = from;
		return true;
	}

		//Copy symbols - and the wires running between them - to another
		//sheet (or the same one), the way the editor's copy and paste does:
		//Diagram::toXml in copy mode, Diagram::fromXml, PasteDiagramCommand,
		//which gives every pasted symbol a new uuid. One undo step. Like the
		//editor, a copy drops arrow and coil links. Tags: the editor clears
		//them on paste by default (diagramcommands/erase-label-on-copy);
		//labels "keep" turns that setting off for this one paste only.
	if (action == QStringLiteral("copy_symbols"))
	{
		QETProject *project = resolveProject(command, error);
		if (!project) {
			return false;
		}
		Diagram *source = resolveDiagram(command, error);
		if (!source) {
			return false;
		}
		const QList<Diagram *> diagrams = project->diagrams();
		const int to = command.value(QStringLiteral("to_sheet")).toInt(diagrams.indexOf(source));
		if (to < 0 || to >= diagrams.size())
		{
			error = QStringLiteral("to_sheet %1 is outside 0..%2").arg(to).arg(diagrams.size() - 1);
			return false;
		}
		Diagram *target = diagrams.at(to);
		if (target->isReadOnly())
		{
			error = QStringLiteral("sheet %1 is read only").arg(target->title());
			return false;
		}
		QStringList wanted;
		for (const QJsonValue &v : command.value(QStringLiteral("uuids")).toArray()) {
			wanted << QUuid(v.toString()).toString();
		}
		if (wanted.isEmpty())
		{
			error = QStringLiteral("copy_symbols needs uuids (symbols on the source sheet)");
			return false;
		}
		QList<Element *> picked;
		for (Element *element : source->elements()) {
			if (wanted.contains(element->uuid().toString())) picked << element;
		}
		if (picked.size() != wanted.size())
		{
			error = QStringLiteral("%1 of %2 uuids are not symbols on sheet %3")
					.arg(wanted.size() - picked.size()).arg(wanted.size()).arg(diagrams.indexOf(source));
			return false;
		}
		const QString labels = command.value(QStringLiteral("labels")).toString(QStringLiteral("erase"));
		if (labels != QLatin1String("erase") && labels != QLatin1String("keep"))
		{
			error = QStringLiteral("labels is \"erase\" or \"keep\"");
			return false;
		}

			//Serialize exactly these symbols: the selection is what toXml
			//copies, so it is set for the call and then put back.
		const QList<QGraphicsItem *> had_selected = source->selectedItems();
		source->clearSelection();
		QRectF bounds;
		for (Element *element : picked)
		{
			element->setSelected(true);
			bounds |= element->sceneBoundingRect();
		}
		QDomDocument document = source->toXml(false, true);
		source->clearSelection();
		for (QGraphicsItem *item : had_selected) {
			item->setSelected(true);
		}

		const QPointF offset(command.value(QStringLiteral("dx")).toDouble(),
				     command.value(QStringLiteral("dy")).toDouble());
		DiagramContent content;
		QDomElement root = document.documentElement();
		target->fromXml(root, bounds.topLeft() + offset, false, &content);
		if (!content.count())
		{
			error = QStringLiteral("nothing was pasted");
			return false;
		}

		QSettings settings;
		const QString key = QStringLiteral("diagramcommands/erase-label-on-copy");
		const QVariant erase_was = settings.value(key);
		if (labels == QLatin1String("keep")) settings.setValue(key, false);
		target->undoStack().push(new PasteDiagramCommand(target, content));
		if (labels == QLatin1String("keep"))
		{
			if (erase_was.isValid()) settings.setValue(key, erase_was);
			else settings.remove(key);
		}

		QJsonArray symbols;
		for (Element *element : content.m_elements) {
			symbols << elementToJson(element);
		}
		result[QStringLiteral("sheet")] = to;
		result[QStringLiteral("symbols")] = symbols;
		result[QStringLiteral("wires")] = int(content.m_conductors_to_move.size());
		return true;
	}

		//Copy a sheet so the original stays as it is and the copy is
		//edited. QETProject::duplicateDiagram is the one copier - the
		//panel's "Copy and paste" uses it too - and gives every copied
		//symbol a new uuid, so the copy's wires and arrow pairs belong to
		//the copy and not to the source. Default position: right after
		//the source, the later sheets moving up one.
	if (action == QStringLiteral("duplicate_sheet"))
	{
		QETProject *project = resolveProject(command, error);
		if (!project) {
			return false;
		}
		Diagram *source = resolveDiagram(command, error);
		if (!source) {
			return false;
		}

		const int source_index = project->diagrams().indexOf(source);
		const int index = command.contains(QStringLiteral("index"))
				? command.value(QStringLiteral("index")).toInt()
				: source_index + 1;
		if (index < 0 || index > project->diagrams().size())
		{
			error = QStringLiteral("index %1 is outside 0..%2")
					.arg(index).arg(project->diagrams().size());
			return false;
		}

		int dropped_links = 0;
		Diagram *copy = project->duplicateDiagram(source, index, &dropped_links);
		if (!copy)
		{
			error = QStringLiteral("the project refused to copy the sheet");
			return false;
		}
		if (!applyFolioProperties(copy, command, error)) {
			return false;
		}

		result = folioToJson(copy);
		result[QStringLiteral("source")] = source_index;
		result[QStringLiteral("source_title")] = source->title();
		result[QStringLiteral("source_symbols")] = source->elements().size();
		result[QStringLiteral("source_wires")] = source->conductors().size();
		result[QStringLiteral("dropped_links")] = dropped_links;
		return true;
	}

		//Export the OPEN project with the command line's own writers
		//(CLIExport), so a PDF, BOM or net list reflects what is on screen
		//without saving first. A PDF can be a subset of sheets and fitted
		//to an ANSI paper size.
	if (action == QStringLiteral("export_project"))
	{
		QETProject *project = resolveProject(command, error);
		if (!project) {
			return false;
		}
		QString kind, path, paper;
		if (!takeString(command, QStringLiteral("kind"), kind) || kind.isEmpty()
		    || !takeString(command, QStringLiteral("path"), path) || path.isEmpty())
		{
			error = QStringLiteral("export_project needs kind and path");
			return false;
		}
		if (!QFileInfo(path).isAbsolute())
		{
			error = QStringLiteral("path must be absolute");
			return false;
		}
		takeString(command, QStringLiteral("paper"), paper);
		QList<int> sheets;
		for (const QJsonValue &v : command.value(QStringLiteral("sheets")).toArray()) sheets << v.toInt();
		if (CLIExport::exportProject(*project, kind, path, sheets, paper) != 0)
		{
			error = QStringLiteral("export failed (kind %1); the editor's log has the reason").arg(kind);
			return false;
		}
		const QFileInfo written(path);
		result[QStringLiteral("path")] = path;
		result[QStringLiteral("kind")] = kind;
		result[QStringLiteral("bytes")] = written.isFile() ? double(written.size()) : 0.0;
		return true;
	}

	if (action == QStringLiteral("screenshot"))
	{
		QETDiagramEditor *editor = firstEditor();
		if (!editor)
		{
			error = QStringLiteral("no diagram editor is open");
			return false;
		}

			//grab() renders the window's own widgets — the folio view, the
			//panels, the docks — regardless of what is stacked on top of it,
			//and works the same under X11 and Wayland. Separate dialogs are
			//their own windows and do not appear.
		const QPixmap pixmap = editor->grab();
		if (pixmap.isNull())
		{
			error = QStringLiteral("the editor window could not be captured");
			return false;
		}

		QString path;
		takeString(command, QStringLiteral("path"), path);
		if (path.isEmpty()) {
			putPngBase64(pixmap, result);
		}
		else if (!pixmap.save(path))
		{
			error = QStringLiteral("could not write the image to ") + path;
			return false;
		}
		else {
			result[QStringLiteral("path")] = path;
		}
		result[QStringLiteral("width")] = pixmap.width();
		result[QStringLiteral("height")] = pixmap.height();
		result[QStringLiteral("window_title")] = editor->windowTitle();
		return true;
	}

	if (action == QStringLiteral("update_database"))
	{
		QETProject *project = resolveProject(command, error);
		if (!project) {
			return false;
		}
		project->dataBase()->updateDB();
		return true;
	}

	if (action == QStringLiteral("query"))
	{
		QETProject *project = resolveProject(command, error);
		if (!project) {
			return false;
		}

		const QString sql = command.value(QStringLiteral("sql")).toString();
		if (sql.isEmpty())
		{
			error = QStringLiteral("query needs a sql field");
			return false;
		}
		if (!isReadOnlyQuery(sql))
		{
			error = QStringLiteral("only a single SELECT is allowed — "
					       "the project is edited through the other actions");
			return false;
		}

			//The database is rebuilt from the live scene on demand: an AI pass
			//that runs right after the user finished wiring must not read a
			//snapshot taken before those edits.
		if (command.value(QStringLiteral("refresh")).toBool(true)) {
			project->dataBase()->updateDB();
		}

		QSqlQuery db_query = project->dataBase()->newQuery(sql);
		if (!db_query.exec())
		{
			error = db_query.lastError().text();
			return false;
		}

		QJsonArray rows;
		QJsonArray columns;
		bool first = true;
		while (db_query.next())
		{
			const QSqlRecord record = db_query.record();
			QJsonObject row;
			for (int i = 0 ; i < record.count() ; ++i)
			{
				if (first) {
					columns << record.fieldName(i);
				}
				row[record.fieldName(i)] = record.value(i).toString();
			}
			first = false;
			rows << row;
		}

		result[QStringLiteral("columns")] = columns;
		result[QStringLiteral("rows")] = rows;
		result[QStringLiteral("row_count")] = rows.size();
		return true;
	}

	error = QStringLiteral("unknown action: ") + action;
	return false;
}

/**
	@brief AiCommands::resolveProject
	@param command : may carry a "project" index; without one the focused
	project is used, and failing that the first one open.
	@param error
	@return the project the command applies to, or nullptr
*/
QETProject *AiCommands::resolveProject(const QJsonObject &command, QString &error)
{
	const auto projects = openedProjects();
	if (projects.isEmpty())
	{
		error = QStringLiteral("no project is open");
		return nullptr;
	}

	if (command.contains(QStringLiteral("project")))
	{
		const int index = command.value(QStringLiteral("project")).toInt();
		if (index < 0 || index >= projects.size())
		{
			error = QStringLiteral("no project at index ") + QString::number(index);
			return nullptr;
		}
		return projects.at(index);
	}

		//currentProjectView() follows the MDI focus, which an AI command should
		//not depend on — but when it does answer, it is the best guess.
	if (QETDiagramEditor *editor = firstEditor())
	{
		if (ProjectView *project_view = editor->currentProjectView())
		{
			if (project_view->project()) {
				return project_view->project();
			}
		}
	}
	return projects.first();
}

/**
	@brief AiCommands::resolveDiagram
	@param command : may carry a "sheet" index (0 based, within the project);
	without one the focused folio is used, and failing that the first one.
	@param error
	@return the folio the command applies to, or nullptr
*/
Diagram *AiCommands::resolveDiagram(const QJsonObject &command, QString &error)
{
	QETProject *project = resolveProject(command, error);
	if (!project) {
		return nullptr;
	}

	const auto diagrams = project->diagrams();
	if (diagrams.isEmpty())
	{
		error = QStringLiteral("the project has no sheet");
		return nullptr;
	}

	if (command.contains(QStringLiteral("sheet")))
	{
		const int index = command.value(QStringLiteral("sheet")).toInt();
		if (index < 0 || index >= diagrams.size())
		{
			error = QStringLiteral("no sheet at index ") + QString::number(index);
			return nullptr;
		}
		return diagrams.at(index);
	}

	for (QETDiagramEditor *editor : QETApp::diagramEditors())
	{
		for (ProjectView *project_view : editor->openedProjects())
		{
			if (project_view->project() != project) {
				continue;
			}
			if (DiagramView *view = project_view->currentDiagram())
			{
				if (view->diagram()) {
					return view->diagram();
				}
			}
		}
	}
	return diagrams.first();
}

/**
	@brief AiCommands::elementByUuid
	@param project
	@param uuid : the uuid string as reported by list_elements
	@return the matching element of the project, or nullptr
*/
Element *AiCommands::elementByUuid(QETProject *project, const QString &uuid)
{
	if (!project || uuid.isEmpty()) {
		return nullptr;
	}

	for (Diagram *diagram : project->diagrams())
	{
		for (Element *element : diagram->elements())
		{
			if (element->uuid().toString() == uuid) {
				return element;
			}
		}
	}
	return nullptr;
}

/**
	@brief AiCommands::conductorById
	@param project
	@param id : the id string as reported by list_conductors
	@return the matching conductor of the project, or nullptr
*/
Conductor *AiCommands::conductorById(QETProject *project, const QString &id)
{
	if (!project || id.isEmpty()) {
		return nullptr;
	}

	for (Diagram *diagram : project->diagrams())
	{
		for (Conductor *conductor : diagram->conductors())
		{
			if (projectDataBase::conductorUuid(conductor) == id) {
				return conductor;
			}
		}
	}
	return nullptr;
}

/**
	@brief AiCommands::terminalFromJson
	Resolve one end of a conductor.
	@param project
	@param end : {"symbol": uuid, "terminal": index} — or "terminal_name"
	instead of "terminal", which is how a wire list actually reads ("DISC
	[L1-out]"). The index is authoritative when both are given.
	@param error : filled with the reason when the end cannot be resolved
	@return the terminal, or nullptr

	Names are not required to be unique within an element, so a name that
	matches more than one terminal is rejected rather than silently taking the
	first — landing a wire on the wrong pole of a disconnect is exactly the
	sort of error nobody finds by looking at the drawing.
*/
Terminal *AiCommands::terminalFromJson(QETProject *project,
				       const QJsonObject &end,
				       QString &error)
{
	if (end.isEmpty())
	{
		error = QStringLiteral("expected an object with a symbol and a terminal");
		return nullptr;
	}

	const QString element_uuid = end.value(QStringLiteral("symbol")).toString();
	Element *element = elementByUuid(project, element_uuid);
	if (!element)
	{
		error = QStringLiteral("no symbol with uuid ") + element_uuid;
		return nullptr;
	}

	const QList<Terminal *> terminals = element->terminals();
	if (terminals.isEmpty())
	{
		error = element->actualLabel() + QStringLiteral(" has no terminal");
		return nullptr;
	}

	if (end.contains(QStringLiteral("terminal")))
	{
		const int index = end.value(QStringLiteral("terminal")).toInt(-1);
		if (index < 0 || index >= terminals.size())
		{
			error = QStringLiteral("terminal index %1 is out of range, %2 has %3")
					.arg(index).arg(element->actualLabel()).arg(terminals.size());
			return nullptr;
		}
		return terminals.at(index);
	}

	QString name;
	if (takeString(end, QStringLiteral("terminal_name"), name) && !name.isEmpty())
	{
		Terminal *found = nullptr;
		for (Terminal *terminal : terminals)
		{
			if (terminal->name() != name) {
				continue;
			}
			if (found)
			{
				error = QStringLiteral("%1 has more than one terminal named %2 — "
						       "address it by index instead")
						.arg(element->actualLabel(), name);
				return nullptr;
			}
			found = terminal;
		}
		if (!found)
		{
			QStringList available;
			for (Terminal *terminal : terminals) {
				available << terminal->name();
			}
			error = QStringLiteral("%1 has no terminal named %2 (has: %3)")
					.arg(element->actualLabel(), name, available.join(QStringLiteral(", ")));
			return nullptr;
		}
		return found;
	}

	error = QStringLiteral("expected a terminal index or a terminal_name");
	return nullptr;
}

/**
	@brief AiCommands::elementToJson
	@param element
	@return what a client needs to reason about an element: where it is, both
	in scene coordinates and as the folio cell its label formula can quote,
	its terminals, and everything the bill of materials reads.
*/
QJsonObject AiCommands::elementToJson(Element *element)
{
	QJsonObject object;
	if (!element) {
		return object;
	}

	Diagram *diagram = element->diagram();
	object[QStringLiteral("uuid")] = element->uuid().toString();
	object[QStringLiteral("name")] = element->name();
	object[QStringLiteral("label")] = element->actualLabel();
	object[QStringLiteral("x")] = element->pos().x();
	object[QStringLiteral("y")] = element->pos().y();
	object[QStringLiteral("rotation")] = element->rotation();
	object[QStringLiteral("location")] = element->location().projectCollectionPath();

	if (diagram)
	{
		object[QStringLiteral("sheet")] = diagram->project()
				? diagram->project()->folioIndex(diagram) : -1;
		object[QStringLiteral("position")] =
				diagram->convertPosition(element->scenePos()).toString();
	}

		//The footprint the symbol actually occupies on the folio. A conductor
		//routed across it breaks the rule that wires do not run over
		//components, and that is only checkable against a real rectangle.
	const QRectF bounding = element->sceneBoundingRect();
	QJsonObject rect_object;
	rect_object[QStringLiteral("x")] = bounding.x();
	rect_object[QStringLiteral("y")] = bounding.y();
	rect_object[QStringLiteral("width")] = bounding.width();
	rect_object[QStringLiteral("height")] = bounding.height();
	object[QStringLiteral("bounding_rect")] = rect_object;

	const DiagramContext context = element->elementInformations();
	QJsonObject info;
	for (const QString &key : context.keys()) {
		info[key] = context[key].toString();
	}
	object[QStringLiteral("info")] = info;

		//The element's own texts, with their footprint. An element label is
		//parked wherever the element definition put it, which on some symbols
		//is on top of the body — reporting the box is what lets a caller find
		//that without looking at a rendering, and move_element_text fixes it.
	QJsonArray texts;
	for (DynamicElementTextItem *text_item : element->dynamicTextItems())
	{
		const QRectF rect = text_item->boundingRect();
		QJsonObject text_object;
		text_object[QStringLiteral("info_name")] = text_item->infoName();
		text_object[QStringLiteral("text")] = text_item->toPlainText();
		text_object[QStringLiteral("text_from")] =
				text_item->textFrom() == DynamicElementTextItem::UserText ? QStringLiteral("user")
				: text_item->textFrom() == DynamicElementTextItem::CompositeText ? QStringLiteral("composite")
				: QStringLiteral("info");
		text_object[QStringLiteral("x")] = text_item->pos().x();
		text_object[QStringLiteral("y")] = text_item->pos().y();
		text_object[QStringLiteral("width")] = rect.width();
		text_object[QStringLiteral("height")] = rect.height();
		text_object[QStringLiteral("rotation")] = text_item->rotation();
		text_object[QStringLiteral("text_size")] = text_item->font().pointSize();
		texts << text_object;
	}
	object[QStringLiteral("texts")] = texts;

	QJsonArray terminals;
	for (Terminal *terminal : element->terminals())
	{
		QJsonObject terminal_object;
		terminal_object[QStringLiteral("uuid")] = terminal->uuid().toString();
		terminal_object[QStringLiteral("name")] = terminal->name();
			//The docking point, not the terminal item's origin — that is where
			//a conductor actually lands, so it is the coordinate worth knowing.
		terminal_object[QStringLiteral("x")] = terminal->dockConductor().x();
		terminal_object[QStringLiteral("y")] = terminal->dockConductor().y();
		terminal_object[QStringLiteral("wires")] = terminal->conductorsCount();
		terminals << terminal_object;
	}
	object[QStringLiteral("terminals")] = terminals;

		//What this symbol is linked to: the partner of a sheet-reference
		//arrow (which joins two pins with nothing drawn between them), or
		//the master / slaves of a coil and its contacts. A client building
		//nets or a wire list needs this and must not have to read the file.
	static const QHash<int, QString> link_types = {
		{Element::Simple, QStringLiteral("none")},
		{Element::NextReport, QStringLiteral("next_sheet_arrow")},
		{Element::PreviousReport, QStringLiteral("previous_sheet_arrow")},
		{Element::Master, QStringLiteral("master")},
		{Element::Slave, QStringLiteral("slave")},
		{Element::Terminale, QStringLiteral("terminal")},
		{Element::Thumbnail, QStringLiteral("thumbnail")},
		{Element::ConductorDefinition, QStringLiteral("wire_definition")}};
	object[QStringLiteral("link_type")] =
			link_types.value(element->linkType(), QStringLiteral("unknown"));
	QJsonArray links;
	for (Element *other : element->linkedElements())
	{
		QJsonObject link;
		link[QStringLiteral("uuid")] = other->uuid().toString();
		link[QStringLiteral("label")] = other->actualLabel();
		if (Diagram *other_diagram = other->diagram())
		{
			link[QStringLiteral("sheet")] =
					other_diagram->project()->diagrams().indexOf(other_diagram);
		}
		links << link;
	}
	object[QStringLiteral("links")] = links;

	return object;
}

/**
	@brief AiCommands::conductorToJson
	@param conductor
	@return the from/to of one wire — the raw material of a wire list.
*/
QJsonObject AiCommands::conductorToJson(Conductor *conductor)
{
	QJsonObject object;
	if (!conductor) {
		return object;
	}

	const ConductorProperties properties = conductor->properties();
	object[QStringLiteral("id")] = projectDataBase::conductorUuid(conductor);
	object[QStringLiteral("text")] = properties.text;
	object[QStringLiteral("formula")] = properties.m_formula;
	object[QStringLiteral("function")] = properties.m_function;
	object[QStringLiteral("wire_color")] = properties.m_wire_color;
	object[QStringLiteral("wire_section")] = properties.m_wire_section;
	object[QStringLiteral("line_weight")] = properties.cond_size;
	object[QStringLiteral("bus")] = properties.m_bus;
	object[QStringLiteral("cable")] = properties.m_cable;
	object[QStringLiteral("tension_protocol")] = properties.m_tension_protocol;
	object[QStringLiteral("type")] = ConductorProperties::typeToString(properties.type);

	Diagram *diagram = conductor->diagram();
	if (diagram && diagram->project()) {
		object[QStringLiteral("sheet")] = diagram->project()->folioIndex(diagram);
	}

		//The text's placement and footprint, so a caller can find collisions
		//by comparing rectangles instead of by looking at a rendering.
	if (ConductorTextItem *text_item = conductor->textItem())
	{
		const QRectF rect = text_item->boundingRect();
		QJsonObject text_object;
		text_object[QStringLiteral("x")] = text_item->pos().x();
		text_object[QStringLiteral("y")] = text_item->pos().y();
		text_object[QStringLiteral("width")] = rect.width();
		text_object[QStringLiteral("height")] = rect.height();
		text_object[QStringLiteral("rotation")] = text_item->rotation();
		text_object[QStringLiteral("visible")] = properties.m_show_text;
		text_object[QStringLiteral("moved_by_user")] = text_item->wasMovedByUser();
		object[QStringLiteral("text_item")] = text_object;
	}

	const auto end_to_json = [diagram](Terminal *terminal) {
		QJsonObject end;
		if (!terminal) {
			return end;
		}
		end[QStringLiteral("terminal")] = projectDataBase::conductorName(terminal);
		end[QStringLiteral("terminal_id")] = projectDataBase::conductorEnd(terminal);
		if (Element *element = terminal->parentElement())
		{
			end[QStringLiteral("symbol")] = element->uuid().toString();
			end[QStringLiteral("terminal_index")] = element->terminals().indexOf(terminal);
			end[QStringLiteral("label")] = element->actualLabel();
			if (diagram) {
				end[QStringLiteral("position")] =
						diagram->convertPosition(element->scenePos()).toString();
			}
		}
		return end;
	};

	object[QStringLiteral("from")] = end_to_json(conductor->terminal1);
	object[QStringLiteral("to")] = end_to_json(conductor->terminal2);

		//The route the wire actually takes, in folio coordinates. Needed to
		//check it against the element footprints — a wire drawn across a
		//symbol is a drafting error whatever the netlist says.
	QJsonArray points;
	const auto polygons = conductor->path().toSubpathPolygons();
	for (const QPolygonF &polygon : polygons)
	{
		for (const QPointF &point : polygon)
		{
			const QPointF scene_point = conductor->mapToScene(point);
			QJsonObject point_object;
			point_object[QStringLiteral("x")] = scene_point.x();
			point_object[QStringLiteral("y")] = scene_point.y();
			points << point_object;
		}
	}
	object[QStringLiteral("path")] = points;

	return object;
}

/**
	@brief AiCommands::folioToJson
	@param diagram
	@return the folio's identity and the grid an AI has to place things on
*/
QJsonObject AiCommands::folioToJson(Diagram *diagram)
{
	QJsonObject object;
	if (!diagram) {
		return object;
	}

	const TitleBlockProperties properties = diagram->border_and_titleblock.exportTitleBlock();
	object[QStringLiteral("index")] = diagram->project()
			? diagram->project()->folioIndex(diagram) : -1;
	object[QStringLiteral("uuid")] = diagram->uuid().toString();
	object[QStringLiteral("title")] = properties.title;
	object[QStringLiteral("author")] = properties.author;
	object[QStringLiteral("sheet")] = properties.folio;
	object[QStringLiteral("plant")] = properties.plant;
	object[QStringLiteral("locmach")] = properties.locmach;
	object[QStringLiteral("indexrev")] = properties.indexrev;
	object[QStringLiteral("date")] = properties.date.toString(Qt::ISODate);
	object[QStringLiteral("rows")] = diagram->border_and_titleblock.rowsCount();
	object[QStringLiteral("columns")] = diagram->border_and_titleblock.columnsCount();
	object[QStringLiteral("width")] = diagram->border_and_titleblock.diagramWidth();
	object[QStringLiteral("height")] = diagram->border_and_titleblock.diagramHeight();
	object[QStringLiteral("symbol_count")] = diagram->elements().size();
	object[QStringLiteral("wire_count")] = diagram->conductors().size();

	return object;
}

/**
	@brief AiCommands::applyFolioProperties
	Apply the title block and border fields a command carries to a sheet.
	Absent fields are left alone. A "size" names an ANSI sheet preset;
	explicit rows/columns fields still win over it.
	@param diagram
	@param command
	@param error : filled when the size is not a known preset
	@return false when the command could not be applied
*/
bool AiCommands::applyFolioProperties(Diagram *diagram,
				      const QJsonObject &command,
				      QString &error)
{
	if (!diagram) {
		error = QStringLiteral("no sheet");
		return false;
	}
	BorderProperties border = diagram->border_and_titleblock.exportBorder();
	TitleBlockProperties title_block = diagram->border_and_titleblock.exportTitleBlock();
	if (!applySheetFields(title_block, border, command, error)) {
		return false;
	}
	diagram->border_and_titleblock.importBorder(border);
	diagram->border_and_titleblock.importTitleBlock(title_block);
	return true;
}

/**
	@brief AiCommands::applySheetFields
	The title block and grid fields of a sheet command, applied to property
	objects - shared by a sheet (add_sheet, set_sheet, duplicate_sheet) and
	by the project's defaults for new sheets (project_defaults), so both
	read the same fields the same way.
*/
bool AiCommands::applySheetFields(TitleBlockProperties &properties,
				  BorderProperties &border,
				  const QJsonObject &command,
				  QString &error)
{
		//ANSI sheet presets, landscape. The grid is chosen so the printed
		//sheet — grid plus QET's 10 px margin and 60 px title block — has
		//the paper's proportions at about 80 px per inch, so text prints the
		//same size on every sheet of a set. Printed areas: A 880x680,
		//B 1360x880, C 1770x1360, D 2730x1760, E 3530x2720.
	QString size;
	if (takeString(command, QStringLiteral("size"), size))
	{
		struct Preset { int columns; double column_width; int rows; double row_height; };
		static const QHash<QString, Preset> presets = {
			{QStringLiteral("A"), {17, 50.0,  6, 100.0}},   //  8.5 x 11 in
			{QStringLiteral("B"), {19, 70.0,  8, 100.0}},   // 11 x 17 in
			{QStringLiteral("C"), {29, 60.0, 16,  80.0}},   // 17 x 22 in
			{QStringLiteral("D"), {45, 60.0, 21,  80.0}},   // 22 x 34 in
			{QStringLiteral("E"), {50, 70.0, 33,  80.0}},   // 34 x 44 in
		};
		QString key = size.trimmed().toUpper();
		key.remove(QStringLiteral("ANSI"));
		key = key.trimmed();
		if (!presets.contains(key))
		{
			error = QStringLiteral("unknown sheet size \"%1\" — use A, B, C, D or E").arg(size);
			return false;
		}
		const Preset preset = presets.value(key);
		border.columns_count = preset.columns;
		border.columns_width = preset.column_width;
		border.rows_count = preset.rows;
		border.rows_height = preset.row_height;
	}

	QString value;
	if (takeString(command, QStringLiteral("title"), value)) {
		properties.title = value;
	}
	if (takeString(command, QStringLiteral("author"), value)) {
		properties.author = value;
	}
	if (takeString(command, QStringLiteral("sheet_label"), value)) {
		properties.folio = value;
	}
	if (takeString(command, QStringLiteral("plant"), value)) {
		properties.plant = value;
	}
	if (takeString(command, QStringLiteral("locmach"), value)) {
		properties.locmach = value;
	}
	if (takeString(command, QStringLiteral("indexrev"), value)) {
		properties.indexrev = value;
	}
	if (takeString(command, QStringLiteral("filename"), value)) {
		properties.filename = value;
	}
	if (takeString(command, QStringLiteral("date"), value))
	{
		if (value == QLatin1String("now")) {
			properties.date = QDate::currentDate();
		} else {
			properties.date = QDate::fromString(value, Qt::ISODate);
		}
	}

	if (command.contains(QStringLiteral("rows"))) {
		border.rows_count = command.value(QStringLiteral("rows")).toInt();
	}
	if (command.contains(QStringLiteral("columns"))) {
		border.columns_count = command.value(QStringLiteral("columns")).toInt();
	}
	if (command.contains(QStringLiteral("rows_height"))) {
		border.rows_height = command.value(QStringLiteral("rows_height")).toDouble();
	}
	if (command.contains(QStringLiteral("columns_width"))) {
		border.columns_width = command.value(QStringLiteral("columns_width")).toDouble();
	}
	return true;
}

/**
	@brief AiCommands::isReadOnlyQuery
	The project database is the AI's read path, never its write path: edits
	have to go through the actions so they land on the undo stack and on the
	scene the user is looking at.
	@param query
	@return true if query is a single SELECT statement
*/
bool AiCommands::isReadOnlyQuery(const QString &query)
{
	const QString trimmed = query.trimmed();
	if (!trimmed.startsWith(QStringLiteral("SELECT"), Qt::CaseInsensitive)) {
		return false;
	}

		//Refuse anything stacked behind the SELECT. A trailing ; is fine.
	const int separator = trimmed.indexOf(QLatin1Char(';'));
	return separator == -1 || separator == trimmed.length() - 1;
}

namespace {

/**
	One field of a command, as the JSON Schema an MCP client reads.
*/
struct FieldSpec
{
	const char *name;
	const char *type; ///< string, number, integer, boolean, object, array
	const char *doc;
	bool required = false;
	QJsonObject extra; ///< enum, properties, items, additionalProperties…
};

QJsonObject fieldSchema(const FieldSpec &field)
{
	QJsonObject schema = field.extra;
	if (field.type && *field.type) {
		schema[QStringLiteral("type")] = QString::fromLatin1(field.type);
	}
	if (field.doc && *field.doc) {
		schema[QStringLiteral("description")] = QString::fromUtf8(field.doc);
	}
	return schema;
}

/**
	Build one tool entry: the MCP shape (name, description, inputSchema),
	plus "action" so a --ai-cmd caller reading capabilities finds the key
	it has always used.
*/
QJsonObject toolSpec(const char *name,
		     const char *doc,
		     const QList<FieldSpec> &fields)
{
	QJsonObject properties;
	QJsonArray required;
	for (const FieldSpec &field : fields)
	{
		properties[QString::fromLatin1(field.name)] = fieldSchema(field);
		if (field.required) {
			required << QString::fromLatin1(field.name);
		}
	}

	QJsonObject schema;
	schema[QStringLiteral("type")] = QStringLiteral("object");
	schema[QStringLiteral("properties")] = properties;
	if (!required.isEmpty()) {
		schema[QStringLiteral("required")] = required;
	}

	QJsonObject tool;
	tool[QStringLiteral("name")] = QString::fromLatin1(name);
	tool[QStringLiteral("action")] = QString::fromLatin1(name);
	tool[QStringLiteral("description")] = QString::fromUtf8(doc);
	tool[QStringLiteral("inputSchema")] = schema;
	return tool;
}

QJsonObject enumOf(std::initializer_list<const char *> values)
{
	QJsonArray array;
	for (const char *value : values) {
		array << QString::fromLatin1(value);
	}
	QJsonObject extra;
	extra[QStringLiteral("enum")] = array;
	return extra;
}

QJsonObject stringMap()
{
	QJsonObject strings;
	strings[QStringLiteral("type")] = QStringLiteral("string");
	QJsonObject extra;
	extra[QStringLiteral("additionalProperties")] = strings;
	return extra;
}

QJsonObject arrayOfObjects()
{
	QJsonObject item;
	item[QStringLiteral("type")] = QStringLiteral("object");
	QJsonObject extra;
	extra[QStringLiteral("items")] = item;
	extra[QStringLiteral("minItems")] = 1;
	return extra;
}

QJsonObject arrayOfStrings()
{
	QJsonObject item;
	item[QStringLiteral("type")] = QStringLiteral("string");
	QJsonObject extra;
	extra[QStringLiteral("items")] = item;
	extra[QStringLiteral("minItems")] = 1;
	return extra;
}

QJsonObject arrayOfIntegers()
{
	QJsonObject item;
	item[QStringLiteral("type")] = QStringLiteral("integer");
	QJsonObject extra;
	extra[QStringLiteral("items")] = item;
	extra[QStringLiteral("minItems")] = 1;
	return extra;
}

	//One end of a wire: {element, terminal | terminal_name}
QJsonObject terminalEnd()
{
	QJsonObject element;
	element[QStringLiteral("type")] = QStringLiteral("string");
	element[QStringLiteral("description")] = QStringLiteral("symbol uuid, from list_symbols");
	QJsonObject index;
	index[QStringLiteral("type")] = QStringLiteral("integer");
	index[QStringLiteral("description")] = QStringLiteral(
				"terminal index within the symbol (authoritative when terminal_name is also given)");
	QJsonObject name;
	name[QStringLiteral("type")] = QStringLiteral("string");
	name[QStringLiteral("description")] = QStringLiteral(
				"terminal name as the symbol prints it (e.g. L1, 13, A1); refused if two terminals share it");

	QJsonObject properties;
	properties[QStringLiteral("symbol")] = element;
	properties[QStringLiteral("terminal")] = index;
	properties[QStringLiteral("terminal_name")] = name;

	QJsonObject extra;
	extra[QStringLiteral("properties")] = properties;
	extra[QStringLiteral("required")] = QJsonArray{QStringLiteral("symbol")};
	return extra;
}

FieldSpec projectField()
{
	return {"project", "integer",
		"index from list_projects; default: the project the user is looking at"};
}

FieldSpec folioField()
{
	return {"sheet", "integer",
		"0-based sheet index within the project; default: the sheet the user is looking at"};
}

	//The title block and grid, shared by add_folio and set_folio.
QList<FieldSpec> titleBlockFields()
{
	return {
		{"size", "string", "ANSI sheet size, landscape: A (8.5x11 in), B (11x17), C (17x22), D (22x34) or E (34x44). Sets the grid so the printed sheet has that paper's proportions at ~80 px per inch; explicit rows/columns fields override it", false,
		 enumOf({"A", "B", "C", "D", "E"})},
		{"title", "string", "sheet title"},
		{"sheet_label", "string", "the sheet's own label in the title block, e.g. \"1/3\" or a name; QET's %id/%total formulas also work"},
		{"author", "string", "author"},
		{"plant", "string", "installation designation (the = part of a reference designation)"},
		{"locmach", "string", "location designation (the + part)"},
		{"indexrev", "string", "revision index"},
		{"filename", "string", "file name shown in the title block"},
		{"date", "string", "ISO date YYYY-MM-DD, or \"now\""},
		{"rows", "integer", "number of grid rows (A, B, C…)"},
		{"columns", "integer", "number of grid columns (0, 1, 2…)"},
		{"rows_height", "number", "row height in scene units"},
		{"columns_width", "number", "column width in scene units"},
	};
}

	//The wire properties shared by add_conductor and set_conductor.
QList<FieldSpec> conductorPropertyFields()
{
	return {
		{"text", "string", "the wire number / label; applies to the whole potential, not one segment"},
		{"show_text", "boolean", "draw the wire text on the sheet (a numbered wire whose text is hidden looks unnumbered)"},
		{"function", "string", "wire function"},
		{"tension_protocol", "string", "voltage or protocol, e.g. 24VDC, Modbus"},
		{"wire_color", "string", "wire colour"},
		{"wire_section", "string", "cross-section, e.g. 1.5 mm²"},
		{"line_weight", "number", "drawn line thickness (default 1; e.g. 3 for network cabling and other cables that should read heavier than the wiring)"},
		{"bus", "string", "bus name"},
		{"cable", "string", "cable name the wire runs in"},
	};
}

QList<FieldSpec> joined(QList<FieldSpec> left, const QList<FieldSpec> &right)
{
	left.append(right);
	return left;
}

}

/**
	@brief AiCommands::toolSpecs
	@return the command set as MCP tools, one entry per action: name,
	description and a JSON Schema for the fields. McpServer serves this as
	tools/list and the capabilities action returns it verbatim, so a client
	asks the running instance what it understands instead of guessing.
*/
QJsonArray AiCommands::toolSpecs()
{
	QJsonArray tools;

	tools << toolSpec("capabilities",
		"List every action this instance understands, with its schema. Same "
		"content as the MCP tools/list.",
		{});

	tools << toolSpec("batch",
		"Run many commands in one call, in order. Each entry is a command object "
		"({\"action\": …, …fields}); the reply carries one {ok, result|error} per "
		"command. Stops at the first failure unless keep_going is true. Use this "
		"for anything beyond a few commands — a real drawing is hundreds. A batch "
		"cannot nest.",
		{{"commands", "array", "the commands to run", true, arrayOfObjects()},
		 {"keep_going", "boolean", "continue past a failing command (default false)"}});

	tools << toolSpec("list_projects",
		"The projects open in the editor, with the index the other tools take as "
		"\"project\", the file path, title and sheet count. Start here.",
		{});

	tools << toolSpec("new_project",
		"Create a new, empty project in the running editor (one sheet). Returns "
		"its index. Give it a path now or with save_project later.",
		{{"path", "string", "where the .qet will be saved"},
		 {"title", "string", "project title"}});

	tools << toolSpec("open_project",
		"Open an existing .qet file in the editor. Returns the project index.",
		{{"path", "string", "absolute path of the .qet", true}});

	tools << toolSpec("save_project",
		"Write a project to disk. Fails if it has no file path yet and none is given.",
		{projectField(),
		 {"path", "string", "save under this path (sets the project's file path)"}});

	tools << toolSpec("close_project",
		"Close a project in the editor. Refuses a project with unsaved changes "
		"unless discard is true, in which case the changes are dropped without "
		"any dialog. The remaining projects' indices shift down: call "
		"list_projects again before addressing them.",
		{projectField(),
		 {"discard", "boolean", "drop unsaved changes instead of refusing (default false)"}});

	tools << toolSpec("add_sheet",
		"Append or insert a sheet and set its title block and grid in the same "
		"call. Returns the sheet with its index and grid geometry. Not "
		"undoable.",
		joined(QList<FieldSpec>{projectField(),
		 {"index", "integer", "insert position; default: append at the end"}},
		 titleBlockFields()));

	tools << toolSpec("project_defaults",
		"What a NEW sheet starts with: the project's default title block, grid "
		"and wire properties, and the project's title. Fields given are set "
		"(the same title block and grid fields add_sheet takes, size presets "
		"included); the reply is always the current defaults. Existing sheets "
		"are not touched. Not undoable, like the editor's project properties.",
		joined(QList<FieldSpec>{projectField(),
		 {"project_title", "string", "the project's own title"},
		 {"wire_color", "string", "default wire colour for new wires"},
		 {"wire_section", "string", "default wire cross-section, e.g. 0.75 mm²"},
		 {"wire_text", "string", "default text of a new, unnumbered wire"}},
		 titleBlockFields()));

	tools << toolSpec("set_sheet",
		"Edit a sheet's title block fields and grid. Absent fields are left "
		"alone. Not undoable.",
		joined(QList<FieldSpec>{projectField(), folioField()}, titleBlockFields()));

	tools << toolSpec("list_sheets",
		"Every sheet of a project with title block, grid (rows, columns, sizes) "
		"and symbol/wire counts.",
		{projectField()});

	tools << toolSpec("copy_symbols",
		"Copy symbols, with the wires running between them, to another sheet "
		"or the same one - the editor's own copy and paste: every copy gets a "
		"new uuid, one undo step. Placed where the originals are, shifted by "
		"dx/dy. Like the editor, the copy drops arrow and coil links. labels: "
		"erase (default, as the editor does: tags, formula, comment, location "
		"and wire numbers cleared) or keep. Returns the new symbols.",
		{projectField(),
		 {"sheet", "integer", "0-based index of the source sheet; default: the sheet the user is looking at"},
		 {"uuids", "array", "the symbols to copy, on the source sheet", true, arrayOfStrings()},
		 {"to_sheet", "integer", "0-based index of the target sheet; default: the source sheet"},
		 {"dx", "number", "shift on the target, scene units (default 0)"},
		 {"dy", "number", "shift on the target, scene units (default 0)"},
		 {"labels", "string", "erase (default) or keep"}});

	tools << toolSpec("duplicate_sheet",
		"Copy a sheet — title block, border, every symbol, wire, text, shape "
		"and picture on it — to a new sheet, by default inserted right after "
		"the source so the later sheets move up one. The source is not "
		"touched. Every copied symbol gets a new uuid, wires dock to the "
		"copies, and an arrow pair or master/slave link that lies wholly on "
		"the sheet is rebuilt between the copies; a link to a symbol on "
		"another sheet is dropped (its partner stays with the original) and "
		"counted in dropped_links. Title block fields given here are applied "
		"to the copy. Like add_sheet it is not on the undo stack. The sheet "
		"indices after the insert point shift up: call list_sheets again.",
		joined(QList<FieldSpec>{projectField(),
		 {"sheet", "integer", "0-based index of the sheet to copy; default: the sheet the user is looking at"},
		 {"index", "integer", "insert position for the copy; default: right after the source"}},
		 titleBlockFields()));

	tools << toolSpec("move_sheet",
		"Move a sheet to a new position, the way dragging its tab does: the "
		"sheets in between shift by one, and every cross reference, sheet "
		"number and %f/%id text follows. Not undoable, like the editor's own "
		"tab move. Returns the sheet with its new index and the old one in from.",
		{projectField(),
		 {"sheet", "integer", "0-based index of the sheet to move; default: the sheet the user is looking at"},
		 {"to", "integer", "its new 0-based index"}});

	tools << toolSpec("delete_sheet",
		"Delete a sheet from a project — the editor's own Delete-folio. Like "
		"it, the removal is NOT undoable, so a sheet holding symbols or wires "
		"is refused unless force is given, and the last remaining sheet is "
		"never deleted. The other sheets' indices shift down: call list_sheets "
		"again before addressing them. This is how continuation sheets left "
		"behind by add_table with paginate are cleaned up.",
		{projectField(), folioField(),
		 {"force", "boolean", "delete even when the sheet holds symbols or wires (default false)"}});

	tools << toolSpec("add_symbol",
		"Place a symbol on a sheet. The path names a symbol in a library: "
		"common://… for the stock library (browse it in the Libraries panel; "
		"e.g. common://10_electric/20_manufacturers_articles/…), custom://… for "
		"the user's own, or an absolute .elmt path inside a library dir. "
		"Coordinates are scene units at the symbol origin and snap to the grid "
		"unless snap is false. Returns the symbol with uuid, bounding_rect, "
		"terminals and texts. Prefer info.formula over label for tags that must "
		"follow the symbol when the user drags it (e.g. \"Q%c%l\").",
		{projectField(), folioField(),
		 {"path", "string", "symbol location: common://…, custom://… or an absolute .elmt path", true},
		 {"x", "number", "scene x of the symbol origin", true},
		 {"y", "number", "scene y of the symbol origin", true},
		 {"on_conflict", "string", "when the project already embeds a different symbol under this file name (a regenerated library file): coexist (default — the new one is imported under a numbered name), replace (the embedded one is overwritten; symbols already placed from it keep their picture) or keep (use the embedded one, ignore the file)", false,
		  enumOf({"coexist", "replace", "keep"})},
		 {"rotation", "number", "degrees, multiples of 90"},
		 {"label", "string", "literal label (does not follow the symbol; prefer info.formula)"},
		 {"info", "object", "symbol information: label, formula, designation, manufacturer, manufacturer_reference, description, comment, supplier, quantity, unit, function, location, plant… formula accepts %F %f %c %l %id %prefix", false, stringMap()},
		 {"snap", "boolean", "snap the position to the sheet grid (default true)"}});

	tools << toolSpec("move_symbol",
		"Move and/or rotate a placed symbol. Only the fields given change.",
		{projectField(),
		 {"uuid", "string", "symbol uuid from list_symbols", true},
		 {"x", "number", "new scene x"},
		 {"y", "number", "new scene y"},
		 {"rotation", "number", "degrees"},
		 {"snap", "boolean", "snap to the grid (default true)"}});

	tools << toolSpec("set_symbol_info",
		"Set symbol information: designation, manufacturer, manufacturer_reference, "
		"label, formula, description, comment, supplier, quantity, unit, function, "
		"location, plant… These feed the bill of materials. info.formula wins over "
		"info.label and accepts %F %f %c %l %id %prefix — a formula re-derives "
		"itself when the user drags the symbol, a literal label does not.",
		{projectField(),
		 {"uuid", "string", "symbol uuid from list_symbols", true},
		 {"info", "object", "the information keys to set (others are kept)", true, stringMap()}});

	tools << toolSpec("link_symbols",
		"Link a sheet reference arrow to its opposite number on another sheet "
		"(a \"next\" arrow to a \"coming\" arrow), or a master symbol to a slave "
		"(a coil to its contacts). This is what puts the cross reference (e.g. "
		"3-D10) on the symbol. Link reference pairs BEFORE drawing any wire to "
		"them, or the editor may open a modal dialog that blocks the channel.",
		{projectField(),
		 {"uuid", "string", "one symbol of the pair", true},
		 {"to_uuid", "string", "the other symbol", true}});

	tools << toolSpec("unlink_symbols",
		"Remove every link a symbol has (master/slave or sheet reference). The "
		"cross-reference table QET draws for a linked master disappears with the "
		"links; a formerly linked section then shows its own label, so set one "
		"with set_symbol_info if it should still read the device's tag.",
		{projectField(),
		 {"uuid", "string", "the symbol to unlink (either side of the link)", true}});

	tools << toolSpec("delete_symbols",
		"Delete placed symbols, and with them every wire attached to them — "
		"what the editor's Delete key does, one undo step per sheet. All or "
		"nothing: an unknown uuid deletes nothing. This is how a symbol is "
		"swapped for another kind (e.g. a \"next sheet\" arrow for a \"previous "
		"sheet\" arrow so the pair can be linked): delete_symbols, add_symbol, "
		"add_wire.",
		{projectField(),
		 {"uuids", "array", "uuids of the symbols to delete", false, arrayOfStrings()},
		 {"uuid", "string", "one uuid, instead of (or as well as) uuids"}});

	tools << toolSpec("add_symbol_text",
		"Add a text to a placed symbol, attached to it like its label: either a "
		"free text (text) or a text showing one of the symbol's information "
		"fields (info_name). Positions are in the symbol's own coordinates, so "
		"they rotate with it; give rotation = 360 - the symbol's rotation to "
		"keep the text upright, or keep_visual_rotation. Sheet-reference arrows "
		"overwrite their label text with the partner's zone once linked, so a "
		"name for the wire goes in a free text.",
		{projectField(),
		 {"uuid", "string", "symbol uuid", true},
		 {"text", "string", "content of a free text"},
		 {"info_name", "string", "instead of text: the information field to show (label, designation, comment…)"},
		 {"x", "number", "x relative to the symbol (default 0)"},
		 {"y", "number", "y relative to the symbol (default 0)"},
		 {"rotation", "number", "text angle in degrees, in the symbol's frame"},
		 {"font_size", "number", "point size (default: the editor's dynamic text font)"},
		 {"keep_visual_rotation", "boolean", "stay upright when the symbol rotates (default false)"}});

	tools << toolSpec("move_symbol_text",
		"Move, turn or resize one of a symbol's texts (default: its label). Some "
		"symbols park the label on top of their own body; list_symbols reports "
		"every text's x/y/width/height and text_size, so a collision is found by "
		"rectangle rather than by eye — and when two texts cannot be separated by "
		"moving them, because the rows they belong to are closer together than the "
		"text is tall, text_size is what actually resolves it.",
		{projectField(),
		 {"uuid", "string", "symbol uuid", true},
		 {"info_name", "string", "which text: label (default), designation, comment…"},
		 {"match_text", "string", "instead of info_name: pick the text whose current content is exactly this (user texts have no info name)"},
		 {"text", "string", "new content for a user text"},
		 {"x", "number", "absolute x relative to the symbol"},
		 {"y", "number", "absolute y relative to the symbol"},
		 {"dx", "number", "shift x by this much"},
		 {"dy", "number", "shift y by this much"},
		 {"rotation", "number", "text angle in degrees; 0 straightens a tag that turned sideways with a rotated symbol"},
		 {"text_size", "integer", "point size of this text. list_symbols reports the current one; a symbol's texts are 9 pt by default, which draws a box about 22 scene units tall — taller than the 20 unit pin pitch, so references on neighbouring terminals overlap until this is reduced"}});

	tools << toolSpec("list_symbols",
		"The placed symbols of a project or one sheet: uuid, name, label, "
		"position (scene x/y and the sheet cell like D10), rotation, "
		"bounding_rect (the footprint wires must not cross), info, each text with "
		"its box, and each terminal with its docking point and wire count.",
		{projectField(), folioField()});

	tools << toolSpec("add_text",
		"Place an independent text item on a sheet (notes, headings — not "
		"symbol labels or wire numbers, which have their own tools).",
		{projectField(), folioField(),
		 {"text", "string", "the text", true},
		 {"x", "number", "scene x", true},
		 {"y", "number", "scene y", true}});

	tools << toolSpec("list_texts",
		"The independent texts of a sheet (notes, headings), each with its "
		"content, position, box and an index — top-to-bottom, left-to-right. "
		"Texts have no uuid: set_text and delete_texts address them by index, "
		"exact content (match_text) or a prefix.",
		{projectField(), folioField()});

	tools << toolSpec("set_text",
		"Edit ONE independent text: new content and/or a new position. Pick it "
		"by index (from list_texts), match_text (exact content) or prefix; an "
		"ambiguous prefix is refused rather than rewriting the wrong note.",
		{projectField(), folioField(),
		 {"index", "integer", "the text's index from list_texts"},
		 {"match_text", "string", "the text's exact current content"},
		 {"prefix", "string", "the start of the text's current content (must match exactly one)"},
		 {"text", "string", "new content"},
		 {"x", "number", "new scene x"},
		 {"y", "number", "new scene y"},
		 {"dx", "number", "shift x by this much"},
		 {"dy", "number", "shift y by this much"},
		 {"rotation", "number", "angle in degrees"}});

	tools << toolSpec("delete_texts",
		"Delete independent texts: by index, exact content (match_text), a "
		"prefix (every text starting with it) or all: true for every text on "
		"the sheet. One undo step.",
		{projectField(), folioField(),
		 {"index", "integer", "one text, by index from list_texts"},
		 {"match_text", "string", "every text whose content is exactly this"},
		 {"prefix", "string", "every text whose content starts with this"},
		 {"all", "boolean", "every independent text on the sheet"}});

	tools << toolSpec("list_tables",
		"The database-backed tables on a sheet (bom, summary, wire list): "
		"uuid, name, position and box.",
		{projectField(), folioField()});

	tools << toolSpec("move_table",
		"Move a table to a new position (x/y absolute, or dx/dy).",
		{projectField(), folioField(),
		 {"uuid", "string", "table uuid from list_tables"},
		 {"name", "string", "instead of uuid: the table's name (must be unique on the sheet)"},
		 {"x", "number", "new scene x"},
		 {"y", "number", "new scene y"},
		 {"dx", "number", "shift x by this much"},
		 {"dy", "number", "shift y by this much"}});

	tools << toolSpec("delete_tables",
		"Delete tables by uuid, name, or all: true for every table on the "
		"sheet — the way to replace a table whose query was wrong: "
		"delete_tables, add_table.",
		{projectField(), folioField(),
		 {"uuid", "string", "table uuid from list_tables"},
		 {"name", "string", "every table with this name"},
		 {"all", "boolean", "every table on the sheet"}});

	tools << toolSpec("add_shape",
		"Draw a shape on a sheet: a line, rectangle, ellipse or polygon — "
		"enclosure outlines, DIN rails, a dashed boundary round a subassembly, "
		"leader lines onto a photograph. These are drawing, not circuit: they "
		"have no terminals, carry no potential and never appear in a wire list "
		"or bill of materials, so use a symbol for anything that is a part. "
		"Geometry is in scene coordinates (a line and a rectangle both take "
		"two points; a polygon takes points), snapped to the grid unless snap "
		"is false.",
		{projectField(), folioField(),
		 {"kind", "string", "line, rectangle, ellipse or polygon", true,
		  enumOf({"line", "rectangle", "ellipse", "polygon"})},
		 {"x1", "number", "first point / corner x"},
		 {"y1", "number", "first point / corner y"},
		 {"x2", "number", "second point / opposite corner x"},
		 {"y2", "number", "second point / opposite corner y"},
		 {"points", "array", "polygon only: the corners, [{x, y}, …]", false, arrayOfObjects()},
		 {"closed", "boolean", "polygon only: join the last point back to the first"},
		 {"style", "string", "line style (default solid)", false,
		  enumOf({"solid", "dashed", "dotted", "dash_dot", "dash_dot_dot", "none"})},
		 {"line_weight", "number", "line thickness (default 1)"},
		 {"color", "string", "line colour, e.g. #000000 or black"},
		 {"fill", "string", "fill colour, or \"none\" (default) — an unfilled shape lets the drawing under it show through, which is what an outline round existing symbols wants"},
		 {"x_radius", "number", "rectangle only: corner rounding in x"},
		 {"y_radius", "number", "rectangle only: corner rounding in y"},
		 {"z", "number", "stacking depth"},
		 {"snap", "boolean", "snap the points to the grid (default true)"}});

	tools << toolSpec("list_shapes",
		"The drawn shapes of a sheet: index, kind, geometry in the form that "
		"kind takes, line style and fill, and the box each covers. Shapes have "
		"no uuid — set_shape and delete_shapes address them by this index, "
		"top-to-bottom then left-to-right.",
		{projectField(), folioField()});

	tools << toolSpec("set_shape",
		"Move, reshape or restyle one drawn shape, by its index from "
		"list_shapes. Geometry fields replace the shape's own (x1/y1/x2/y2, or "
		"points for a polygon); dx/dy shift the whole shape where it stands.",
		{projectField(), folioField(),
		 {"index", "integer", "the shape's index from list_shapes", true},
		 {"x1", "number", "new first point / corner x"},
		 {"y1", "number", "new first point / corner y"},
		 {"x2", "number", "new second point / opposite corner x"},
		 {"y2", "number", "new second point / opposite corner y"},
		 {"points", "array", "polygon only: replacement corners", false, arrayOfObjects()},
		 {"dx", "number", "shift the whole shape in x"},
		 {"dy", "number", "shift the whole shape in y"},
		 {"closed", "boolean", "polygon only: join the last point back to the first"},
		 {"style", "string", "line style", false,
		  enumOf({"solid", "dashed", "dotted", "dash_dot", "dash_dot_dot", "none"})},
		 {"line_weight", "number", "line thickness"},
		 {"color", "string", "line colour"},
		 {"fill", "string", "fill colour, or \"none\""},
		 {"x_radius", "number", "rectangle only: corner rounding in x"},
		 {"y_radius", "number", "rectangle only: corner rounding in y"},
		 {"z", "number", "stacking depth"},
		 {"snap", "boolean", "snap new points to the grid (default true)"}});

	tools << toolSpec("delete_shapes",
		"Delete drawn shapes: one by index (from list_shapes), or all: true "
		"for every shape on the sheet. One undo step.",
		{projectField(), folioField(),
		 {"index", "integer", "one shape, by index from list_shapes"},
		 {"all", "boolean", "every shape on the sheet"}});

	tools << toolSpec("check_sheet",
		"Audit a sheet (or the whole project) against the drafting rules this "
		"channel is held to, with the geometry done for you instead of by "
		"eye or by hand: wire_over_symbol (a wire segment crossing a symbol's "
		"footprint — the symbols the wire docks to are skipped, since its own "
		"terminals sit on their rectangles), symbol_overlap, text_overlap, "
		"text_over_symbol (a symbol's own label is allowed to sit on it), "
		"image_collision (a picture landing on a note or on another picture — "
		"symbols are left out, since annotating a picture is normal), and "
		"wire_without_number — which raises looks_auto_created for a wire "
		"carrying neither number nor function BETWEEN TWO NAMED SYMBOLS, the "
		"signature of one nothing drew on purpose (a junction-dot rail "
		"segment is unnumbered by design and stays a warning). Then THE "
		"HOOKUP RULE, three checks on how a potential reaches a pin: "
		"potential_feed — a pin that takes a named potential takes it from "
		"its OWN sheet-reference arrow, on the pin's own row, one straight "
		"wire with the potential's name sitting on it, never a rail dragged "
		"past a row of pins and never a run from wherever the supply happens "
		"to sit; it reports issue no_feed (warning: nothing feeds it yet), "
		"not_from_arrow (error: something else does), stub_not_straight and "
		"stub_unnamed. A terminal counts as a potential when its own name is "
		"one, or when the symbol's tag is one and every position on it "
		"therefore carries it (TB24, TB0V, TBPE). long_run_not_arrowed — a "
		"wire long enough to cross the sheet belongs on a linked arrow pair "
		"instead; a wire already on an arrow is left alone however long. "
		"arrow_unlinked — an arrow linked to nothing is a dead end, the "
		"potential stops at the arrowhead; link the pair BEFORE drawing "
		"either stub. Run it after a "
		"build pass and before calling a drawing done. Findings carry the "
		"tags, not uuids alone, so they read as sentences.",
		{projectField(), folioField(),
		 {"checks", "array", "run only these checks (default: all)", false, arrayOfStrings()},
		 {"limit", "integer", "most findings to return (default 200); counts are always complete"},
		 {"overlap_ratio", "number", "how much of the smaller symbol must be covered before symbol_overlap reports (0-1, default 0.4) — a symbol's rectangle includes its terminal stubs, so neighbours in a staggered row always clip each other a little"},
		 {"text_margin", "number", "smallest intersection, in scene units, that counts as a text collision (default 2)"},
		 {"wire_margin", "number", "how far inside a symbol's footprint a wire must run before wire_over_symbol reports (default 1) — terminals dock on the boundary and routes run along grid lines, so wires graze these rectangles constantly"},
		 {"potentials", "array", "the potential names potential_feed holds pins to (default 24V, 0V, GND, PE, US, UM, A1, A2, L1, L2, L3, V+, V-; case, a leading + and a trailing DC are not differences). Two names are deliberately absent: a bare N, because connectors letter their contacts A..Z and every N contact would report as an unfed neutral, and bare digits like 24, because contact 24 of a relay's 23-24 pair is not the 24 V rail — a strip TAGGED 24 still reads as 24V. Pass your own list to draw neutral", false, arrayOfStrings()},
		 {"max_run", "number", "how long a wire may run, in scene units, before long_run_not_arrowed asks for an arrow pair (default 300)"}});

	tools << toolSpec("undo",
		"Undo the last change to a project — the editor's own Ctrl+Z, on the "
		"project's one undo stack, so it covers every sheet. steps undoes "
		"several. This is the way back from a build pass that went wrong; "
		"undo_history first if you need to see how far back to go.",
		{projectField(),
		 {"steps", "integer", "how many commands to undo (default 1)"}});

	tools << toolSpec("redo",
		"Redo the last undone change to a project (Ctrl+Shift+Z). Note that "
		"making any new change discards what was waiting to be redone, as it "
		"does in the editor.",
		{projectField(),
		 {"steps", "integer", "how many commands to redo (default 1)"}});

	tools << toolSpec("undo_history",
		"The project's undo stack: every command in order with the editor's "
		"own wording, which of them are already undone, the current position "
		"and whether the project is at its last saved state (clean). Use it "
		"to see what a batch actually did, and to count the steps back to "
		"where a drawing was right.",
		{projectField()});

	tools << toolSpec("read_log",
		"The editor's log: one file a day in its data dir, written by every "
		"warning and info the application emits, including ones that are not "
		"shown on screen (a table too short for its rows, failed signal "
		"connections, each AI command). Returns the LAST lines, oldest first.",
		{{"lines", "integer", "how many of the newest matching lines (default 100, max 2000)"},
		 {"contains", "string", "keep only lines containing this text, case-insensitive (e.g. \"Warning\", \"Table limitation\")"},
		 {"date", "string", "which day, yyyyMMdd (default today)"}});

	tools << toolSpec("add_image",
		"Place a picture on a sheet from an image file on this machine (PNG, "
		"JPG, BMP, SVG) — isometric views, photographs, a scanned drawing to "
		"trace over. The project file carries the image inside it as base64 "
		"PNG, so a 4 MB photo grows the .qet by about that much whatever size "
		"it is drawn at: use resample_width to drop the stored pixels first. "
		"width (or height) is the size wanted on the sheet and sets the scale; "
		"scaling pivots on the picture's centre. Images sit under the wires "
		"and symbols, so one dropped behind a drawing stays a backdrop.",
		{projectField(), folioField(),
		 {"path", "string", "image file to place, an absolute path on this machine", true},
		 {"x", "number", "scene x of the picture's drawn top-left corner (default 0) — the same x list_images reports, so a picture lands where you put it whatever it is scaled to"},
		 {"y", "number", "scene y of the drawn top-left corner (default 0)"},
		 {"width", "number", "drawn width in scene units — sets the scale from the image's own pixel width"},
		 {"height", "number", "instead of width: drawn height in scene units"},
		 {"scale", "number", "scale factor instead of width/height (default 1 = one scene unit per pixel)"},
		 {"resample_width", "integer", "resize the STORED image to this many pixels wide before embedding it — how a big photo goes in without bloating the project file"},
		 {"rotation", "number", "angle in degrees"},
		 {"z", "number", "stacking depth; default puts the picture under the symbols and wires"}});

	tools << toolSpec("list_images",
		"The pictures placed on a sheet: index, then x/y/width/height as ONE box "
		"— the corner and size the picture really covers, scale and rotation "
		"applied, ready to check against the symbols' bounding_rects (the item's "
		"own pos is reported separately as origin_x/origin_y). Also scale, "
		"rotation and the stored pixel size. Images "
		"have no uuid: move_image and delete_images address them by this "
		"index, top-to-bottom then left-to-right.",
		{projectField(), folioField()});

	tools << toolSpec("move_image",
		"Move, resize or rotate one placed picture, by its index from "
		"list_images. Resizing happens first and pivots on the picture's centre, "
		"then x/y place the drawn top-left corner — the same corner list_images "
		"reports — so a resize and a move in one call land together.",
		{projectField(), folioField(),
		 {"index", "integer", "the picture's index from list_images", true},
		 {"x", "number", "new scene x of the drawn top-left corner"},
		 {"y", "number", "new scene y of the drawn top-left corner"},
		 {"dx", "number", "shift x by this much"},
		 {"dy", "number", "shift y by this much"},
		 {"width", "number", "new drawn width in scene units"},
		 {"height", "number", "instead of width: new drawn height"},
		 {"scale", "number", "new scale factor instead of width/height"},
		 {"rotation", "number", "angle in degrees"},
		 {"z", "number", "stacking depth"},
		 {"snap", "boolean", "snap the position to the grid (default true)"}});

	tools << toolSpec("delete_images",
		"Delete placed pictures: one by index (from list_images), or all: "
		"true for every picture on the sheet. One undo step.",
		{projectField(), folioField(),
		 {"index", "integer", "one picture, by index from list_images"},
		 {"all", "boolean", "every picture on the sheet"}});

	tools << toolSpec("add_wire",
		"Draw a wire between two terminals on the same sheet, exactly as drawing "
		"it by hand would: it joins an existing potential's number and properties "
		"when it touches one, otherwise it is numbered by the sheet's rule. "
		"Explicit fields override either. Wires must not run over components: "
		"check the resulting path against the symbols' bounding_rects.",
		joined(QList<FieldSpec>{projectField(),
		 {"from", "object", "one end: {symbol, terminal | terminal_name}", true, terminalEnd()},
		 {"to", "object", "the other end", true, terminalEnd()}},
		 conductorPropertyFields()));

	tools << toolSpec("list_wires",
		"The wires of a project or one sheet: id, text (wire number), properties, "
		"both ends resolved to symbol uuid/label/terminal, the text item's box "
		"and the route as a polyline (path) in scene coordinates.",
		{projectField(), folioField()});

	tools << toolSpec("delete_wires",
		"Delete wires by the id list_wires reports — what selecting them and "
		"pressing Delete does, one undo step per sheet. All or nothing: an "
		"unknown id deletes nothing. This is how a wire that landed on the "
		"wrong terminal goes away; a stray one is usually recognisable in "
		"list_wires by having neither a number (text) nor a function.",
		{projectField(), folioField(),
		 {"ids", "array", "wire ids to delete, from list_wires", false, arrayOfStrings()},
		 {"id", "string", "one wire id, instead of (or as well as) ids"},
		 {"all", "boolean", "with sheet: every wire on that sheet"}});

	tools << toolSpec("set_wire",
		"Label, route or edit one wire. text and show_text propagate to the "
		"whole potential. path sets the wire's route, the way dragging its "
		"segments does — without it a wire is auto-routed as an L cornered at "
		"the midpoint between its terminals, so a column of wires leaving for "
		"the same block puts every vertical on the same x and they stack. "
		"text_x/text_y move the number off the wire midpoint, where wires "
		"sharing a path stack their texts on top of each other — list_wires "
		"reports each text's position and size so the overlap is found by "
		"intersecting rectangles.",
		joined(QList<FieldSpec>{projectField(),
		 {"id", "string", "wire id from list_wires", true},
		 {"path", "array", "the wire's route: corner points from one terminal to the other, each {x, y} or [x, y]. Every step must be purely horizontal or vertical; zero-length steps are dropped, steps running the same way are merged, and a route given end-to-start is reversed rather than refused. The ends must meet the two terminals (list_wires reports the current route)"},
		 {"text_x", "number", "scene x for the wire text"},
		 {"text_y", "number", "scene y for the wire text"},
		 {"text_rotation", "number", "angle of the wire text in degrees (0 = reading horizontally); a number on a vertical drop is drawn at 270 by default, and parallel drops stack their numbers"},
		 {"text_size", "integer", "point size of this wire's number (default 9)"},
		 {"formula", "string", "numbering formula for this wire"}},
		 conductorPropertyFields()));

	tools << toolSpec("renumber_wires",
		"Renumber every wire in one numbering STYLE, one number per potential, as "
		"ONE undo step - or, without apply, only preview it. Styles: potential "
		"(W{n:4}, the whole run in drawing order), sheet (W{sheet}{sn:2}), grid "
		"({sheet}-{column}.{cn}), io (Input nn -> W2nn, Output nn -> W3nn, others "
		"W1{sn:2}), custom (give pattern). Template tokens: {n} run counter, {sn} "
		"counter within the sheet, {cn} within the grid column, {sheet}, {column}, "
		"{row}, {m} (I/O number); ':k' zero-pads. Left alone: potentials with a "
		"frozen label, texts that are names not numbers (24V, 0V, PE), and "
		"potentials that leave the sheets in scope. The reply lists every "
		"potential old -> new, and any number given twice in duplicates.",
		{projectField(),
		 {"style", "string", "potential | sheet | grid | io | custom (default potential)"},
		 {"pattern", "string", "template replacing the style's (what custom is for)"},
		 {"fallback", "string", "io style: template for potentials no I/O rule matches"},
		 {"sheets", "array", "0-based sheet indexes in scope; default every sheet", false, arrayOfIntegers()},
		 {"apply", "boolean", "apply the renumber (default false: preview only)"}});

	tools << toolSpec("renumber_symbols",
		"Recount device tags in their CURRENT style - type code and zero-padding "
		"kept, numbers recounted per type in drawing order (sheet order given by "
		"order, then row, then x) - as ONE undo step, or without apply only "
		"preview it. A device is everything under one base tag TYPE+NUMBER "
		"(CB05, SW12A): its sections, coil and contacts, net arrows named after "
		"it all follow. Tags not shaped like that (FMD-P1, TBPE-1, 24V) are left "
		"alone, as are frozen and formula labels and devices drawn partly outside "
		"the sheets in scope. Free texts quoting a tag are listed in "
		"mentioned_in, not rewritten. Apply is refused while any new tag would "
		"collide with another device's (duplicates).",
		{projectField(),
		 {"sheets", "array", "0-based sheet indexes in scope; default every sheet", false, arrayOfIntegers()},
		 {"order", "array", "0-based sheet indexes in counting order (a section order); others follow", false, arrayOfIntegers()},
		 {"types", "array", "only these type codes, e.g. [\"CB\", \"K\"]; default every type", false, arrayOfStrings()},
		 {"keep", "array", "tags never renumbered - names that only look numbered, e.g. voltage banks [\"TB24\", \"TB0V\"]", false, arrayOfStrings()},
		 {"apply", "boolean", "apply the renumber (default false: preview only)"}});

	tools << toolSpec("autonum_wires",
		"Number every wire of a project or sheet, once per potential. Uses the "
		"sheet's autonumbering rule; with a prefix, numbers sequentially "
		"(prefix1, prefix2…) instead, so no rule has to be configured first. "
		"Shows the texts unless show_text is false.",
		{projectField(), folioField(),
		 {"prefix", "string", "sequential numbering with this prefix (may be empty string for plain numbers)"},
		 {"start", "integer", "first number for sequential numbering (default 1)"},
		 {"show_text", "boolean", "make the wire texts visible (default true)"}});

	tools << toolSpec("add_table",
		"Add a live, database-backed table to a sheet: a bom (bill of "
		"materials), a sheet summary, or a wire list. paginate spills the overflow "
		"onto new continuation sheets; adjust_to_sheet fills the sheet and moves "
		"the table to its origin, so give each table its own sheet. fit_columns "
		"(default true) widens columns until no header or cell is clipped.",
		{projectField(), folioField(),
		 {"kind", "string", "which table (default bom)", false,
		  enumOf({"bom", "summary", "wirelist"})},
		 {"x", "number", "scene x of the table (default 50)"},
		 {"y", "number", "scene y of the table (default 50)"},
		 {"name", "string", "table name"},
		 {"query", "string", "custom single SELECT over the project database instead of the kind's default"},
		 {"adjust_to_sheet", "boolean", "fill the sheet (default false)"},
		 {"paginate", "boolean", "continue on new sheets when the rows do not fit (default false)"},
		 {"fit_columns", "boolean", "widen columns until nothing clips (default true)"}});

	tools << toolSpec("render_sheet",
		"A PNG of a sheet as it currently looks — your eyes on what the user drew. "
		"Without a path the image is returned inline; with one it is written "
		"there. Use scale (e.g. 2) when small text must be legible.",
		{projectField(), folioField(),
		 {"path", "string", "write the PNG here instead of returning it inline"},
		 {"scale", "number", "multiply the sheet's natural pixel size (default 1)"},
		 {"width", "integer", "exact width in pixels (aspect ratio kept)"},
		 {"height", "integer", "exact height in pixels (aspect ratio kept)"},
		 {"grid", "boolean", "draw the grid dots as the editor shows them (default false: the printed look)"},
		 {"terminals", "boolean", "draw the editor's red/blue terminal marks — every unwired pin stands out (default false: the printed look)"}});

	tools << toolSpec("export_project",
		"Export the OPEN project - unsaved changes included - with the command "
		"line's own writers: pdf (vector, clickable cross references), png or "
		"svg (path is a directory, one file per sheet), bom / cables / wires "
		"(CSV), nets (JSON), links (CSV). For pdf: sheets picks a subset and "
		"paper (A..E) fits each sheet, centred, onto landscape ANSI paper.",
		{projectField(),
		 {"kind", "string", "pdf | png | svg | bom | cables | wires | nets | links", true},
		 {"path", "string", "absolute output file (directory for png/svg)", true},
		 {"sheets", "array", "pdf only: 0-based sheet indexes; default all", false, arrayOfIntegers()},
		 {"paper", "string", "pdf only: A, B, C, D or E landscape; default each page the sheet's own size"}});

	tools << toolSpec("screenshot",
		"A PNG of the editor window as the user sees it — panels, tabs, "
		"selection, docks — for diagnosing GUI state. render_sheet gives the clean "
		"drawing; this shows the application. Separate dialogs are not included.",
		{{"path", "string", "write the PNG here instead of returning it inline"}});

	tools << toolSpec("update_database",
		"Rebuild the project database from the live sheets. query and add_table "
		"do this themselves; call it only when you need a fresh snapshot for "
		"something else.",
		{projectField()});

	tools << toolSpec("query",
		"Run a single SELECT over the project database and get rows back. Views: "
		"element_nomenclature_view (label, designation, manufacturer, "
		"manufacturer_reference, position, folio…), project_summary_view (title, "
		"author, folio, date, pos), conductor_wirelist_view (wire, from_label, "
		"from_terminal, from_position, to_label, to_terminal, to_position, "
		"wire_section, wire_color, folio). Read-only: edits go through the other tools.",
		{projectField(),
		 {"sql", "string", "one SELECT statement", true},
		 {"refresh", "boolean", "rebuild the database from the live sheets first (default true)"}});

	return tools;
}

/**
	@brief AiCommands::canonicalAction
	@param action : a tool/action name, possibly one from before the
	2026-09-07 vocabulary change
	@return the current name
*/
QString AiCommands::canonicalAction(const QString &action)
{
	return legacyActions().value(action, action);
}

/**
	@brief AiCommands::documentation
	@return toolSpecs() as indented JSON text
*/
QString AiCommands::documentation()
{
	return QString::fromUtf8(QJsonDocument(toolSpecs()).toJson(QJsonDocument::Indented));
}
