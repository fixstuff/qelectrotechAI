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
#ifndef AICOMMANDS_H
#define AICOMMANDS_H

#include <QJsonArray>
#include <QJsonObject>
#include <QString>

class Conductor;
class Diagram;
class TitleBlockProperties;
class BorderProperties;
class Element;
class QETProject;
class Terminal;

/**
	@brief The AiCommands class
	Applies the JSON commands that arrive on the AI control channel to the
	documents this instance has open. Two transports feed it: the MCP server
	(McpServer, http://127.0.0.1:8390/mcp — every action is a tool there,
	described by toolSpecs()) and the older --ai-cmd path, forwarded to the
	running instance over the SingleApplication IPC.

	The command set is built around one workflow: the AI does project and
	folio setup and drops the symbols on the page, the user moves them and
	draws the wires, then the AI comes back to label, number and tabulate
	what the user built. That second pass is why the read actions matter as
	much as the write ones — and why nothing here ever touches the .qet on
	disk, which the running editor owns.

	add_conductor exists so the whole chain can also be driven without the
	user in it — generating a drawing from an existing wire list, or proving
	the pipeline end to end. It deliberately follows the same path as drawing
	a wire by hand, potential inheritance and autonumbering included, so an
	AI-drawn conductor is not a second class of wire.

	Every mutation goes through the folio's undo stack, so an AI pass is one
	Ctrl+Z away from being undone.
*/
class AiCommands
{
	public:
		static bool execute(const QJsonObject &command,
				    QJsonObject &result,
				    QString &error);

			/// Every action as an MCP tool: name, description and a JSON
			/// Schema for its fields. The one table both transports read.
		static QJsonArray toolSpecs();
			/// toolSpecs() as indented JSON text.
		static QString documentation();
			/// The current name of an action a client may still call by its
			/// pre-2026-09-07 name (add_folio → add_sheet, list_elements →
			/// list_symbols…); unchanged when the name is already current.
		static QString canonicalAction(const QString &action);

	private:
			//Target resolution
		static QETProject *resolveProject(const QJsonObject &command,
						  QString &error);
		static Diagram *resolveDiagram(const QJsonObject &command,
					       QString &error);
		static Element *elementByUuid(QETProject *project,
					      const QString &uuid);
		static Conductor *conductorById(QETProject *project,
						const QString &id);
		static Terminal *terminalFromJson(QETProject *project,
						  const QJsonObject &end,
						  QString &error);

			//Serialisation of what the user drew
		static QJsonObject elementToJson(Element *element);
		static QJsonObject conductorToJson(Conductor *conductor);
		static QJsonObject folioToJson(Diagram *diagram);

			//Shared helpers
		static bool applySheetFields(TitleBlockProperties &title_block,
					     BorderProperties &border,
					     const QJsonObject &command,
					     QString &error);
		static bool applyFolioProperties(Diagram *diagram,
						 const QJsonObject &command,
						 QString &error);
		static bool isReadOnlyQuery(const QString &query);
};

#endif // AICOMMANDS_H
