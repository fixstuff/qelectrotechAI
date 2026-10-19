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
#include "wirerenumber.h"

#include "../QPropertyUndoCommand/qpropertyundocommand.h"
#include "../diagram.h"
#include "../diagramposition.h"
#include "../qetgraphicsitem/conductor.h"
#include "../qetgraphicsitem/element.h"
#include "../qetgraphicsitem/terminal.h"
#include "../qetproject.h"

#include <QHash>
#include <QRegularExpression>
#include <QSet>
#include <QUndoCommand>
#include <algorithm>

namespace {

	/**
		A text that is a NUMBER this tool may replace: a short letter prefix
		and digits (W0007, W205, 12), or a sheet-grid reference (5-12.3).
		Anything else - 24V, 0V, PE, L1+ - is a NAME and is kept.
	*/
	const QRegularExpression &renumberable()
	{
		static const QRegularExpression re(
			QStringLiteral("^([A-Za-z]{0,3}\\d+|\\d+-\\d+(\\.\\d+)?)$"));
		return re;
	}

	/// Where one end of a wire lands, with what the ordering needs.
	struct Landing
	{
		int sheet = 0;            ///< 0-based
		QPointF point;
		Terminal *terminal = nullptr;
	};

	bool before(const Landing &a, const Landing &b)
	{
		if (a.sheet != b.sheet) return a.sheet < b.sheet;
		if (!qFuzzyCompare(a.point.y() + 1, b.point.y() + 1)) return a.point.y() < b.point.y();
		return a.point.x() < b.point.x();
	}

	/// A junction dot or a sheet arrow is a drawing device, not a landing.
	bool isRealLanding(const Terminal *terminal)
	{
		const Element *element = terminal->parentElement();
		if (!element) return false;
		return !(element->linkType() & (Element::AllReport | Element::Terminale));
	}
}

namespace wirerenumber {

QList<Style> presets()
{
	return {
		{QStringLiteral("potential"), QObject::tr("By potential - W0001, W0002 ... (whole run)"),
		 QStringLiteral("W{n:4}"), {}, QString()},
		{QStringLiteral("sheet"), QObject::tr("Per sheet - W501, W502 ... (sheet + counter)"),
		 QStringLiteral("W{sheet}{sn:2}"), {}, QString()},
		{QStringLiteral("grid"), QObject::tr("Sheet + grid column - 5-12.3"),
		 QStringLiteral("{sheet}-{column}.{cn}"), {}, QString()},
		{QStringLiteral("io"), QObject::tr("By I/O point - W2nn input, W3nn output"),
		 QString(),
		 {{QStringLiteral("^Input\\s*(\\d+)$"), QStringLiteral("W2{m:2}")},
		  {QStringLiteral("^Output\\s*(\\d+)$"), QStringLiteral("W3{m:2}")}},
		 QStringLiteral("W1{sn:2}")},
		{QStringLiteral("custom"), QObject::tr("Custom template"),
		 QStringLiteral("W{n:4}"), {}, QString()},
	};
}

Style preset(const QString &key)
{
	for (const Style &style : presets()) {
		if (style.key == key) return style;
	}
	return Style();
}

QString render(const QString &pattern, const QList<QPair<QString, int>> &numbers,
	       const QString &row, QString *error)
{
	static const QRegularExpression token(QStringLiteral("\\{(\\w+)(?::(\\d+))?\\}"));
	QString out;
	int last = 0;
	auto it = token.globalMatch(pattern);
	while (it.hasNext())
	{
		const QRegularExpressionMatch m = it.next();
		out += pattern.mid(last, m.capturedStart() - last);
		last = m.capturedEnd();
		const QString name = m.captured(1);
		const int width = m.captured(2).isEmpty() ? 0 : m.captured(2).toInt();
		if (name == QLatin1String("row")) {
			out += row;
			continue;
		}
		bool found = false;
		for (const auto &pair : numbers)
		{
			if (pair.first == name)
			{
					//A counter that outgrows its padding is refused, not
					//printed: W{sheet}{sn:2} at sn = 100 on sheet 4 gives
					//W4100, which reads as sheet 41, wire 00.
				const QString digits = QString::number(pair.second);
				if (width > 0 && digits.size() > width)
				{
					if (error) *error = QObject::tr("{%1:%2} reached %3, more digits than :%2 allows - "
									"widen it (e.g. {%1:%4})")
								.arg(name).arg(width).arg(pair.second).arg(digits.size());
					return QString();
				}
				out += digits.rightJustified(width, QLatin1Char('0'));
				found = true;
				break;
			}
		}
		if (!found)
		{
			if (error) *error = QObject::tr("unknown token {%1} in \"%2\"").arg(name, pattern);
			return QString();
		}
	}
	return out + pattern.mid(last);
}

Plan plan(QETProject *project, const Style &style, const QList<int> &sheets)
{
	Plan result;
	if (!project) {
		result.error = QStringLiteral("no project");
		return result;
	}
	if (style.pattern.isEmpty() && style.io_rules.isEmpty()) {
		result.error = QObject::tr("the style has no template");
		return result;
	}
	QList<QRegularExpression> io;
	for (const IoRule &rule : style.io_rules)
	{
		QRegularExpression re(rule.terminal_regex);
		if (!re.isValid() || re.captureCount() < 1) {
			result.error = QObject::tr("I/O rule \"%1\" needs one capture group").arg(rule.terminal_regex);
			return result;
		}
		io << re;
	}

	const QList<Diagram *> diagrams = project->diagrams();
	const QSet<int> scope(sheets.begin(), sheets.end());

		//Every potential once, from QET's own walk: it follows sheet
		//arrows and terminal-type symbols (junction dots, terminal blocks).
	QSet<Conductor *> seen;
	struct Group { QList<Conductor *> conductors; QList<Landing> landings; };
	QList<Group> groups;
	for (int index = 0; index < diagrams.size(); ++index)
	{
		for (Conductor *conductor : diagrams.at(index)->conductors())
		{
			if (seen.contains(conductor)) continue;
			QSet<Conductor *> potential = conductor->relatedPotentialConductors(true);
			potential.insert(conductor);
			Group group;
			for (Conductor *c : potential)
			{
				seen.insert(c);
				group.conductors << c;
				for (Terminal *t : {c->terminal1, c->terminal2})
				{
					if (!t || !c->diagram()) continue;
					group.landings << Landing{diagrams.indexOf(c->diagram()), t->dockConductor(), t};
				}
			}
			std::sort(group.landings.begin(), group.landings.end(), before);
			groups << group;
		}
	}

	struct Ordered { Change change; Landing anchor; };
	QList<Ordered> ordered;
	for (const Group &group : groups)
	{
		if (group.landings.isEmpty()) continue;
		Ordered item;
		item.anchor = group.landings.first();
		Change &change = item.change;
		change.conductors = group.conductors;
		change.sheet = item.anchor.sheet + 1;

		bool in_scope = true;
		bool locked = false;
		QStringList texts;
		for (Conductor *c : group.conductors)
		{
			const int index = diagrams.indexOf(c->diagram());
			if (!scope.isEmpty() && !scope.contains(index)) in_scope = false;
			if (c->freezeLabel()) locked = true;
			if (!c->properties().text.isEmpty()) texts << c->properties().text;
		}
		texts.removeDuplicates();
		texts.sort();
		change.old_text = texts.join(QStringLiteral(" / "));

		if (!scope.isEmpty() && !scope.contains(item.anchor.sheet) && !in_scope) continue;
		for (const Landing &landing : group.landings)
		{
			if (isRealLanding(landing.terminal))
			{
				change.from = landing.terminal->parentElement()->actualLabel()
						+ QLatin1Char(':') + landing.terminal->name();
				break;
			}
		}
		Diagram *anchor_diagram = diagrams.at(item.anchor.sheet);
		const DiagramPosition position = anchor_diagram->convertPosition(item.anchor.point);
		change.at = QStringLiteral("%1-%2%3").arg(change.sheet).arg(position.letter()).arg(position.number());

		if (!in_scope) change.kept = QObject::tr("crosses the sheets in scope");
		else if (locked) change.kept = QObject::tr("locked (frozen label)");
		else if (texts.size() == 1 && !renumberable().match(texts.first()).hasMatch())
			change.kept = QObject::tr("a name, not a number");
		ordered << item;
	}
	std::sort(ordered.begin(), ordered.end(),
		  [](const Ordered &a, const Ordered &b) { return before(a.anchor, b.anchor); });

	int n = 0;
	QHash<int, int> per_sheet;
	QHash<QString, int> per_column;
	QHash<QString, int> uses;
	for (Ordered &item : ordered)
	{
		Change &change = item.change;
		if (!change.kept.isEmpty())
		{
			change.new_text = change.old_text;
			if (!change.old_text.isEmpty()) uses[change.old_text] += 1;
			result.changes << change;
			continue;
		}
		Diagram *diagram = diagrams.at(item.anchor.sheet);
		const DiagramPosition position = diagram->convertPosition(item.anchor.point);
		const QString column_key = QStringLiteral("%1/%2").arg(item.anchor.sheet).arg(position.number());

		QString pattern = style.pattern.isEmpty() ? style.fallback : style.pattern;
		int captured = -1;
		if (!io.isEmpty())
		{
			pattern = style.fallback;
			QList<Landing> landings;
			for (Conductor *c : change.conductors) {
				for (Terminal *t : {c->terminal1, c->terminal2}) {
					if (t) landings << Landing{diagrams.indexOf(c->diagram()), t->dockConductor(), t};
				}
			}
			std::sort(landings.begin(), landings.end(), before);
			for (int r = 0; r < io.size() && captured < 0; ++r)
			{
				for (const Landing &landing : landings)
				{
					const auto m = io.at(r).match(landing.terminal->name());
					if (m.hasMatch())
					{
						captured = m.captured(1).toInt();
						pattern = style.io_rules.at(r).pattern;
						break;
					}
				}
			}
		}
		const bool counted = captured < 0;
		if (counted)
		{
			++n;
			per_sheet[item.anchor.sheet] += 1;
			per_column[column_key] += 1;
		}
		QString error;
		change.new_text = render(pattern,
				{{QStringLiteral("n"), n},
				 {QStringLiteral("sn"), per_sheet.value(item.anchor.sheet)},
				 {QStringLiteral("cn"), per_column.value(column_key)},
				 {QStringLiteral("sheet"), item.anchor.sheet + 1},
				 {QStringLiteral("column"), int(position.number())},
				 {QStringLiteral("m"), captured}},
				position.letter(), &error);
		if (!error.isEmpty()) {
			result.error = error;
			return result;
		}
		uses[change.new_text] += 1;
		result.changes << change;
	}
	for (auto it = uses.cbegin(); it != uses.cend(); ++it) {
		if (it.value() > 1) result.duplicates << it.key();
	}
	result.duplicates.sort();
	return result;
}

int apply(QETProject *project, const Plan &plan)
{
	if (!project || !plan.error.isEmpty()) return 0;
	auto *macro = new QUndoCommand();
	int changed = 0;
	for (const Change &change : plan.changes)
	{
		if (!change.kept.isEmpty() || change.new_text == change.old_text) continue;
		++changed;
		for (Conductor *conductor : change.conductors)
		{
				//The formula is cleared: a wire with a formula recomputes
				//its text from it and would undo the renumber.
			ConductorProperties properties = conductor->properties();
			QVariant old_value, new_value;
			old_value.setValue(properties);
			properties.text = change.new_text;
			properties.m_formula.clear();
			new_value.setValue(properties);
			new QPropertyUndoCommand(conductor, "properties", old_value, new_value, macro);
		}
	}
	if (!changed) {
		delete macro;
		return 0;
	}
	macro->setText(QObject::tr("Renumber %n wire(s)", "undo caption", changed));
	project->undoStack()->push(macro);
	return changed;
}

}
