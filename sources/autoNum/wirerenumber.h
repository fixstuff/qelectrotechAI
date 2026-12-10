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
#ifndef WIRERENUMBER_H
#define WIRERENUMBER_H

#include <QList>
#include <QPair>
#include <QString>
#include <QStringList>

class Conductor;
class QETProject;

/**
	Renumber every wire of a project in one numbering STYLE, one number per
	potential, as one undo step. The editor's "Renumber wires" dialog and
	the AI channel's renumber_wires both go through here.

	A style is a template over a potential:
		{n}       counter over the whole run, in drawing order
		{sn}      counter within the potential's sheet
		{cn}      counter within its sheet grid column
		{sheet}   its sheet number (1-based)
		{column}  its grid column, {row} its grid row letter
		{m}       the number captured by an I/O rule (below)
	":k" after a counter zero-pads it to k digits, e.g. W{n:4} -> W0007.

	An I/O rule maps a terminal name to a number: a potential landing on
	"Input 5" takes the rule's template with {m} = 5. A potential that no
	rule matches takes the fallback template.
*/
namespace wirerenumber
{
	struct IoRule
	{
		QString terminal_regex;   ///< one capture group, the number
		QString pattern;          ///< e.g. W2{m:2}
	};

	struct Style
	{
		QString key;              ///< potential | sheet | grid | io | custom
		QString label;            ///< what the selector shows
		QString pattern;          ///< the template
		QList<IoRule> io_rules;   ///< used first, when not empty
		QString fallback;         ///< for potentials no I/O rule matches
	};

	/// The presets the selector offers, in order.
	QList<Style> presets();
	/// A preset by key; an empty Style when the key is unknown.
	Style preset(const QString &key);

	/**
		One potential: what it is numbered now, what it would be numbered,
		and why it is left alone when it is.
	*/
	struct Change
	{
		QList<Conductor *> conductors;
		QString old_text;
		QString new_text;
		int sheet = 0;            ///< 1-based, where the potential starts
		QString at;               ///< e.g. "5-E27", where it starts
		QString from;             ///< a landing, e.g. "FMD-P1:Input 5"
		QString kept;             ///< empty, or why it is not renumbered
	};

	struct Plan
	{
		QList<Change> changes;    ///< every potential in scope, in order
		QStringList duplicates;   ///< numbers given to more than one potential
		QString error;            ///< set when the style itself is unusable
	};

	/**
		Work out the new numbers without touching anything.
		@param sheets : 0-based sheet indexes in scope; empty = every sheet.
		A potential with a wire outside the scope is left alone.
	*/
	Plan plan(QETProject *project, const Style &style, const QList<int> &sheets = {});

	/// Apply a plan as ONE undo step on the project's stack. Returns how many
	/// potentials changed.
	int apply(QETProject *project, const Plan &plan);

	/// A template with its tokens filled in, or an error message.
	QString render(const QString &pattern, const QList<QPair<QString, int>> &numbers,
		       const QString &row, QString *error = nullptr);
}

#endif // WIRERENUMBER_H
