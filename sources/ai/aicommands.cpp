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
#include "../conductorautonumerotation.h"
#include "../conductorproperties.h"
#include "../dataBase/projectdatabase.h"
#include "../dataBase/ui/elementquerywidget.h"
#include "../dataBase/ui/summaryquerywidget.h"
#include "../diagram.h"
#include "../diagramcommands.h"
#include "../diagramcontext.h"
#include "../diagramposition.h"
#include "../diagramview.h"
#include "../factory/elementfactory.h"
#include "../projectview.h"
#include "../qetapp.h"
#include "../qetdiagrameditor.h"
#include "../qetgraphicsitem/ViewItem/projectdbmodel.h"
#include "../qetgraphicsitem/ViewItem/qetgraphicstableitem.h"
#include "../qetgraphicsitem/conductor.h"
#include "../qetgraphicsitem/conductortextitem.h"
#include "../qetgraphicsitem/dynamicelementtextitem.h"
#include "../qetgraphicsitem/element.h"
#include "../qetgraphicsitem/independenttextitem.h"
#include "../qetgraphicsitem/terminal.h"
#include "../qetproject.h"
#include "../qetresult.h"
#include "../titleblockproperties.h"
#include "../undocommand/addgraphicsobjectcommand.h"
#include "../undocommand/changeelementinformationcommand.h"
#include "../undocommand/linkelementcommand.h"
#include "../utils/qetutils.h"

#include <QDate>
#include <QImage>
#include <QJsonArray>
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
	undo->setText(QObject::tr("Display the conductor text", "undo caption"));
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

}

/**
	@brief AiCommands::execute
	Dispatch one AI command.
	@param command : the parsed JSON object
	@param result : filled with the action's payload when it succeeds
	@param error : filled with the reason when it does not
	@return true on success
*/
bool AiCommands::execute(const QJsonObject &command,
			 QJsonObject &result,
			 QString &error)
{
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
		result[QStringLiteral("actions")] = QJsonDocument::fromJson(
					documentation().toUtf8()).array();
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
			object[QStringLiteral("folio_count")] = projects.at(i)->diagrams().size();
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
		result[QStringLiteral("path")] = project->filePath();
		return true;
	}

	if (action == QStringLiteral("add_folio"))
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
			error = QStringLiteral("the project refused to add a folio");
			return false;
		}
		applyFolioProperties(diagram, command);
		result = folioToJson(diagram);
		return true;
	}

	if (action == QStringLiteral("set_folio"))
	{
		Diagram *diagram = resolveDiagram(command, error);
		if (!diagram) {
			return false;
		}
		applyFolioProperties(diagram, command);
		result = folioToJson(diagram);
		return true;
	}

	if (action == QStringLiteral("list_folios"))
	{
		QETProject *project = resolveProject(command, error);
		if (!project) {
			return false;
		}
		QJsonArray array;
		for (Diagram *diagram : project->diagrams()) {
			array << folioToJson(diagram);
		}
		result[QStringLiteral("folios")] = array;
		return true;
	}

	if (action == QStringLiteral("add_element"))
	{
		Diagram *diagram = resolveDiagram(command, error);
		if (!diagram) {
			return false;
		}

		QString path;
		if (!takeString(command, QStringLiteral("path"), path) || path.isEmpty())
		{
			error = QStringLiteral("add_element needs a path "
					       "(common://…, custom://… or an absolute .elmt path)");
			return false;
		}

		ElementsLocation location(path);
		if (!location.isElement() || !location.exist())
		{
			error = QStringLiteral("no element at ") + path;
			return false;
		}

			//The element has to live in the project's own collection,
			//otherwise the project is not self contained once saved.
		ElementsLocation imported = diagram->project()->importElement(location);
		if (!imported.exist())
		{
			error = QStringLiteral("could not import ") + path
					+ QStringLiteral(" into the project collection");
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
			error = QStringLiteral("could not build the element at ") + path;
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
		if (!info.isEmpty() || takeString(command, QStringLiteral("label"), label))
		{
			DiagramContext context = element->elementInformations();
			for (const QString &key : info.keys()) {
				context.addValue(key, info.value(key).toVariant());
			}
			if (!label.isNull()) {
				context.addValue(QStringLiteral("label"), label);
			}
			element->setElementInformations(context);
		}

		diagram->undoStack().push(
					new AddGraphicsObjectCommand(element, diagram, pos));

		result = elementToJson(element);
		return true;
	}

	if (action == QStringLiteral("move_element"))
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
			error = QStringLiteral("no element with uuid ")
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
			undo->setText(QObject::tr("Move an element", "undo caption"));
			diagram->undoStack().push(undo);
		}
		if (command.contains(QStringLiteral("rotation")))
		{
			auto *undo = new QPropertyUndoCommand(
						element, "rotation",
						QVariant(element->rotation()),
						QVariant(command.value(QStringLiteral("rotation")).toDouble()));
			undo->setText(QObject::tr("Rotate an element", "undo caption"));
			diagram->undoStack().push(undo);
		}

		result = elementToJson(element);
		return true;
	}

	if (action == QStringLiteral("set_element_info"))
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
			error = QStringLiteral("no element with uuid ")
					+ command.value(QStringLiteral("uuid")).toString();
			return false;
		}

		const QJsonObject info = command.value(QStringLiteral("info")).toObject();
		if (info.isEmpty())
		{
			error = QStringLiteral("set_element_info needs a non-empty info object");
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

	if (action == QStringLiteral("link_elements"))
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
			error = QStringLiteral("link_elements needs uuid and to_uuid of two "
					       "placed elements");
			return false;
		}
		if (element == target)
		{
			error = QStringLiteral("an element cannot be linked to itself");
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
			error = QStringLiteral("%1 (%2) cannot link to %3 (%4) — a report "
					       "pairs with the opposite report, a master with a slave")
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

	if (action == QStringLiteral("move_element_text"))
	{
		QETProject *project = resolveProject(command, error);
		if (!project) {
			return false;
		}
		Element *element = elementByUuid(
					project, command.value(QStringLiteral("uuid")).toString());
		if (!element)
		{
			error = QStringLiteral("no element with uuid ")
					+ command.value(QStringLiteral("uuid")).toString();
			return false;
		}

			//"label" is the one worth defaulting to: it is the text an element
			//always has, and the one that collides with the symbol.
		QString info_name = QStringLiteral("label");
		takeString(command, QStringLiteral("info_name"), info_name);

		DynamicElementTextItem *text_item = nullptr;
		QStringList available;
		for (DynamicElementTextItem *candidate : element->dynamicTextItems())
		{
			available << candidate->infoName();
			if (candidate->infoName() == info_name)
			{
				text_item = candidate;
				break;
			}
		}
		if (!text_item)
		{
			error = QStringLiteral("%1 has no text named %2 (has: %3)")
					.arg(element->actualLabel(), info_name,
					     available.join(QStringLiteral(", ")));
			return false;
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
			undo->setText(QObject::tr("Move an element text", "undo caption"));
			if (element->diagram()) {
				element->diagram()->undoStack().push(undo);
			} else {
				undo->redo();
				delete undo;
			}
		}

		result = elementToJson(element);
		return true;
	}

	if (action == QStringLiteral("list_elements"))
	{
		QETProject *project = resolveProject(command, error);
		if (!project) {
			return false;
		}

		QList<Diagram *> diagrams;
		if (command.contains(QStringLiteral("folio")))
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
		result[QStringLiteral("elements")] = array;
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
		result[QStringLiteral("folio")] = diagram->project()->folioIndex(diagram);
		result[QStringLiteral("x")] = pos.x();
		result[QStringLiteral("y")] = pos.y();
		return true;
	}

	if (action == QStringLiteral("add_conductor"))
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
			error = QStringLiteral("add_conductor from: ") + error;
			return false;
		}
		Terminal *t2 = terminalFromJson(
					project,
					command.value(QStringLiteral("to")).toObject(),
					error);
		if (!t2)
		{
			error = QStringLiteral("add_conductor to: ") + error;
			return false;
		}

		Diagram *diagram = t1->diagram();
		if (!diagram || diagram != t2->diagram())
		{
			error = QStringLiteral("both ends must be on the same folio");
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
						QObject::tr("Edit conductor properties", "undo caption"));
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

	if (action == QStringLiteral("list_conductors"))
	{
		QETProject *project = resolveProject(command, error);
		if (!project) {
			return false;
		}

		QList<Diagram *> diagrams;
		if (command.contains(QStringLiteral("folio")))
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
		result[QStringLiteral("conductors")] = array;
		return true;
	}

	if (action == QStringLiteral("set_conductor"))
	{
		QETProject *project = resolveProject(command, error);
		if (!project) {
			return false;
		}
		const QString id = command.value(QStringLiteral("id")).toString();
		Conductor *conductor = conductorById(project, id);
		if (!conductor)
		{
			error = QStringLiteral("no conductor with id ") + id;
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
		if (takeString(command, QStringLiteral("bus"), value)) {
			properties.m_bus = value; other_changed = true;
		}
		if (takeString(command, QStringLiteral("cable"), value)) {
			properties.m_cable = value; other_changed = true;
		}

		if (other_changed)
		{
			QVariant old_value, new_value;
			old_value.setValue(conductor->properties());
			new_value.setValue(properties);
			auto *undo = new QPropertyUndoCommand(
						conductor, "properties", old_value, new_value);
			undo->setText(QObject::tr("Edit conductor properties", "undo caption"));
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
				error = QStringLiteral("this conductor has no text to place");
				return false;
			}
		}

		result = conductorToJson(conductor);
		return true;
	}

	if (action == QStringLiteral("autonum_conductors"))
	{
		QETProject *project = resolveProject(command, error);
		if (!project) {
			return false;
		}

		QList<Diagram *> diagrams;
		if (command.contains(QStringLiteral("folio")))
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
				error = QStringLiteral("folio ")
						+ QString::number(project->folioIndex(diagram))
						+ QStringLiteral(" has no conductor autonumbering rule selected"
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
					QStringLiteral("nomenclature"));
		QString identifier, query;
		if (kind == QStringLiteral("nomenclature"))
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
					+ QStringLiteral(" (nomenclature, summary or wirelist)");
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

		const bool adjust = command.value(QStringLiteral("adjust_to_folio")).toBool(false);
		if (adjust) {
			QetGraphicsTableItem::adjustTableToFolio(table);
		}

			//Columns default to a width that clips "Manufacturer" and
			//"Folio number" down to stubs. A table whose own headers are
			//unreadable is not a deliverable, so widen it to the size at which
			//nothing clips, unless the caller says otherwise. Only ever grows:
			//a caller that asked for a wider table keeps it.
		if (command.value(QStringLiteral("fit_columns")).toBool(true)) {
				//setSize() clamps up to minimumSize() — which already accounts
				//for both header and cell text — and redistributes the columns
				//on the way through. Without it every column keeps the same
				//default width, so "Manufacturer" and "Folio number" are cut to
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
		result[QStringLiteral("folio")] = diagram->project()->folioIndex(diagram);
		result[QStringLiteral("folios")] = folios;
		result[QStringLiteral("x")] = pos.x();
		result[QStringLiteral("y")] = pos.y();
		return true;
	}

	if (action == QStringLiteral("render_folio"))
	{
		Diagram *diagram = resolveDiagram(command, error);
		if (!diagram) {
			return false;
		}

		QString path;
		if (!takeString(command, QStringLiteral("path"), path) || path.isEmpty())
		{
			error = QStringLiteral("render_folio needs a path to write the image to");
			return false;
		}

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
			error = QStringLiteral("the folio has no renderable size");
			return false;
		}

		QImage image(width, height, QImage::Format_RGB32);
		image.fill(Qt::white);
		diagram->toPaintDevice(image, width, height, Qt::KeepAspectRatio);

		if (!image.save(path))
		{
			error = QStringLiteral("could not write the image to ") + path;
			return false;
		}

		result[QStringLiteral("path")] = path;
		result[QStringLiteral("width")] = width;
		result[QStringLiteral("height")] = height;
		result[QStringLiteral("folio")] = diagram->project()
				? diagram->project()->folioIndex(diagram) : -1;
		result[QStringLiteral("element_count")] = diagram->elements().size();
		result[QStringLiteral("conductor_count")] = diagram->conductors().size();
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
	@param command : may carry a "folio" index (0 based, within the project);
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
		error = QStringLiteral("the project has no folio");
		return nullptr;
	}

	if (command.contains(QStringLiteral("folio")))
	{
		const int index = command.value(QStringLiteral("folio")).toInt();
		if (index < 0 || index >= diagrams.size())
		{
			error = QStringLiteral("no folio at index ") + QString::number(index);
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
	@param end : {"element": uuid, "terminal": index} — or "terminal_name"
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
		error = QStringLiteral("expected an object with an element and a terminal");
		return nullptr;
	}

	const QString element_uuid = end.value(QStringLiteral("element")).toString();
	Element *element = elementByUuid(project, element_uuid);
	if (!element)
	{
		error = QStringLiteral("no element with uuid ") + element_uuid;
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
		object[QStringLiteral("folio")] = diagram->project()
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
		text_object[QStringLiteral("x")] = text_item->pos().x();
		text_object[QStringLiteral("y")] = text_item->pos().y();
		text_object[QStringLiteral("width")] = rect.width();
		text_object[QStringLiteral("height")] = rect.height();
		text_object[QStringLiteral("rotation")] = text_item->rotation();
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
		terminal_object[QStringLiteral("conductors")] = terminal->conductorsCount();
		terminals << terminal_object;
	}
	object[QStringLiteral("terminals")] = terminals;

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
	object[QStringLiteral("bus")] = properties.m_bus;
	object[QStringLiteral("cable")] = properties.m_cable;
	object[QStringLiteral("tension_protocol")] = properties.m_tension_protocol;
	object[QStringLiteral("type")] = ConductorProperties::typeToString(properties.type);

	Diagram *diagram = conductor->diagram();
	if (diagram && diagram->project()) {
		object[QStringLiteral("folio")] = diagram->project()->folioIndex(diagram);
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
			end[QStringLiteral("element")] = element->uuid().toString();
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
	object[QStringLiteral("folio")] = properties.folio;
	object[QStringLiteral("plant")] = properties.plant;
	object[QStringLiteral("locmach")] = properties.locmach;
	object[QStringLiteral("indexrev")] = properties.indexrev;
	object[QStringLiteral("date")] = properties.date.toString(Qt::ISODate);
	object[QStringLiteral("rows")] = diagram->border_and_titleblock.rowsCount();
	object[QStringLiteral("columns")] = diagram->border_and_titleblock.columnsCount();
	object[QStringLiteral("width")] = diagram->border_and_titleblock.diagramWidth();
	object[QStringLiteral("height")] = diagram->border_and_titleblock.diagramHeight();
	object[QStringLiteral("element_count")] = diagram->elements().size();
	object[QStringLiteral("conductor_count")] = diagram->conductors().size();

	return object;
}

/**
	@brief AiCommands::applyFolioProperties
	Apply the title block and border fields a command carries to a folio.
	Absent fields are left alone.
	@param diagram
	@param command
*/
void AiCommands::applyFolioProperties(Diagram *diagram, const QJsonObject &command)
{
	if (!diagram) {
		return;
	}

	TitleBlockProperties properties = diagram->border_and_titleblock.exportTitleBlock();
	QString value;
	if (takeString(command, QStringLiteral("title"), value)) {
		properties.title = value;
	}
	if (takeString(command, QStringLiteral("author"), value)) {
		properties.author = value;
	}
	if (takeString(command, QStringLiteral("folio_label"), value)) {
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
	diagram->border_and_titleblock.importTitleBlock(properties);

	if (command.contains(QStringLiteral("rows"))) {
		diagram->border_and_titleblock.setRowsCount(
					command.value(QStringLiteral("rows")).toInt());
	}
	if (command.contains(QStringLiteral("columns"))) {
		diagram->border_and_titleblock.setColumnsCount(
					command.value(QStringLiteral("columns")).toInt());
	}
	if (command.contains(QStringLiteral("rows_height"))) {
		diagram->border_and_titleblock.setRowsHeight(
					command.value(QStringLiteral("rows_height")).toDouble());
	}
	if (command.contains(QStringLiteral("columns_width"))) {
		diagram->border_and_titleblock.setColumnsWidth(
					command.value(QStringLiteral("columns_width")).toDouble());
	}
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

/**
	@brief AiCommands::documentation
	@return the command set as a JSON array, so a client can ask the running
	instance what it understands instead of guessing.
*/
QString AiCommands::documentation()
{
	return QStringLiteral(R"([
{"action":"capabilities","doc":"list the supported actions"},
{"action":"batch","fields":"commands (array), keep_going?","doc":"run many commands in one call — each command otherwise costs a process launch on the sending side, which dominates the time for a real drawing"},
{"action":"list_projects","doc":"open projects and their index"},
{"action":"new_project","fields":"path?, title?","doc":"create a project in the running editor"},
{"action":"open_project","fields":"path","doc":"open an existing .qet"},
{"action":"save_project","fields":"project?, path?","doc":"write the project to disk"},
{"action":"add_folio","fields":"project?, index?, title?, folio_label?, author?, plant?, locmach?, indexrev?, date?, rows?, columns?, rows_height?, columns_width?","doc":"append or insert a folio"},
{"action":"set_folio","fields":"folio?, same fields as add_folio","doc":"edit a folio's title block and grid"},
{"action":"list_folios","fields":"project?","doc":"folios with their grid and item counts"},
{"action":"add_element","fields":"path, x, y, rotation?, folio?, label?, info?, snap?","doc":"place a symbol; path is common://…, custom://… or an absolute .elmt"},
{"action":"move_element","fields":"uuid, x?, y?, rotation?, snap?","doc":"move or rotate a placed symbol"},
{"action":"set_element_info","fields":"uuid, info","doc":"set designation, manufacturer, label… ; info.formula wins over info.label and accepts %F %f %c %l %id %prefix — a formula re-derives itself when the user drags the element, a literal label does not"},
{"action":"link_elements","fields":"uuid, to_uuid","doc":"link a folio report to its opposite number, or a master to a slave — this is what makes a wire continued on another sheet carry a cross reference"},
{"action":"move_element_text","fields":"uuid, info_name? (default label), x?, y?, dx?, dy?","doc":"move one of an element's texts; some symbols park the label on top of their own body"},
{"action":"list_elements","fields":"project?, folio?","doc":"placed symbols with uuid, folio cell, info, terminals and the position and size of each text"},
{"action":"add_text","fields":"text, x, y, folio?","doc":"place an independent text item"},
{"action":"add_conductor","fields":"from {element, terminal|terminal_name}, to {…}, text?, wire_color?, wire_section?, function?, bus?, cable?, tension_protocol?, show_text?","doc":"draw a wire between two terminals, exactly as drawing it by hand would — it inherits an existing potential's number and properties"},
{"action":"list_conductors","fields":"project?, folio?","doc":"wires with both ends resolved to element and terminal"},
{"action":"set_conductor","fields":"id, text?, show_text?, text_x?, text_y?, formula?, function?, wire_color?, wire_section?, bus?, cable?, tension_protocol?","doc":"label one wire; text and show_text propagate to the whole potential. text_x/text_y move the number off the conductor midpoint, which is where wires sharing a path stack their texts — list_conductors reports each text's position and size so collisions can be found without looking at a rendering"},
{"action":"autonum_conductors","fields":"project?, folio?, prefix?, start?, show_text?","doc":"number wires once per potential; uses the folio's autonumbering rule, or plain sequential numbering when a prefix is given; shows the text unless show_text is false"},
{"action":"add_table","fields":"kind (nomenclature|summary|wirelist), folio?, x?, y?, name?, query?, adjust_to_folio?, paginate?, fit_columns?","doc":"add a database-backed table to a folio; paginate spills the overflow onto continuation folios; fit_columns defaults to true and widens the table until no header or cell is clipped"},
{"action":"render_folio","fields":"path, folio?, scale?, width?, height?","doc":"write a png of a folio as it currently looks — the AI's eyes on what the user drew"},
{"action":"update_database","fields":"project?","doc":"rebuild the project database from the live folios"},
{"action":"query","fields":"sql, project?, refresh?","doc":"single SELECT over the project database; views: element_nomenclature_view, project_summary_view, conductor_wirelist_view"}
])");
}
