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
#include "symbolrenumber.h"

#include "../diagram.h"
#include "../diagramcontext.h"
#include "../diagramposition.h"
#include "../qetgraphicsitem/element.h"
#include "../qetgraphicsitem/independenttextitem.h"
#include "../qetproject.h"
#include "../undocommand/changeelementinformationcommand.h"

#include <QHash>
#include <QPointF>
#include <QRegularExpression>
#include <QSet>
#include <QUndoCommand>
#include <algorithm>

namespace {

	/// TYPE letters, the NUMBER straight after them, then any suffix.
	const QRegularExpression &tagShape()
	{
		static const QRegularExpression re(QStringLiteral("^([A-Za-z]+)(\\d+)(.*)$"));
		return re;
	}

	struct Spot
	{
		int rank = 0;             ///< position of the sheet in the counting order
		int sheet = 0;            ///< 0-based
		QPointF point;
	};

	bool before(const Spot &a, const Spot &b)
	{
		if (a.rank != b.rank) return a.rank < b.rank;
		if (!qFuzzyCompare(a.point.y() + 1, b.point.y() + 1)) return a.point.y() < b.point.y();
		return a.point.x() < b.point.x();
	}
}

namespace symbolrenumber {

Plan plan(QETProject *project, const QList<int> &sheets, const QList<int> &order,
	  const QStringList &types, const QStringList &keep)
{
	Plan result;
	if (!project) {
		result.error = QStringLiteral("no project");
		return result;
	}
	const QList<Diagram *> diagrams = project->diagrams();
	const QSet<int> scope(sheets.begin(), sheets.end());

		//The counting order: the sheets given, then every other sheet
	QHash<int, int> rank;
	for (int index : order) {
		if (index >= 0 && index < diagrams.size() && !rank.contains(index)) rank.insert(index, rank.size());
	}
	for (int index = 0; index < diagrams.size(); ++index) {
		if (!rank.contains(index)) rank.insert(index, rank.size());
	}

		//Every symbol under its base tag
	struct Group { QList<Element *> symbols; Spot first; QString type; QString number; };
	QHash<QString, Group> groups;
	for (int index = 0; index < diagrams.size(); ++index)
	{
		for (Element *element : diagrams.at(index)->elements())
		{
			if (element->linkType() & Element::AllReport) continue;
			const auto m = tagShape().match(element->actualLabel().trimmed());
			if (!m.hasMatch()) continue;
			const QString base = m.captured(1) + m.captured(2);
			Group &group = groups[base];
			const Spot spot{rank.value(index), index, element->scenePos()};
			if (group.symbols.isEmpty() || before(spot, group.first)) group.first = spot;
			group.symbols << element;
			group.type = m.captured(1);
			group.number = m.captured(2);
		}
	}

		//Each type keeps its padding: zero-padded if any tag of it is
	QHash<QString, int> width;
	for (auto it = groups.cbegin(); it != groups.cend(); ++it)
	{
		const QString &number = it.value().number;
		if (number.size() > 1 && number.startsWith(QLatin1Char('0'))) {
			width[it.value().type] = qMax(width.value(it.value().type), number.size());
		}
	}

		//Free texts, to say where a tag is quoted (they are not rewritten)
	QList<QPair<int, QString>> notes;
	for (int index = 0; index < diagrams.size(); ++index) {
		for (QGraphicsItem *item : diagrams.at(index)->items()) {
			if (item->type() == IndependentTextItem::Type) {
				notes << qMakePair(index, static_cast<IndependentTextItem *>(item)->toPlainText());
			}
		}
	}

	QList<QString> bases = groups.keys();
	std::sort(bases.begin(), bases.end(), [&groups](const QString &a, const QString &b) {
		return before(groups.value(a).first, groups.value(b).first);
	});

	QHash<QString, int> counter;
	QHash<QString, QString> taken;              ///< new or kept tag -> who has it
	for (const QString &base : bases)
	{
		const Group &group = groups.value(base);
		const bool in_types = types.isEmpty() || types.contains(group.type, Qt::CaseInsensitive);
		bool in_scope = true;
		bool locked = false;
		bool formula = false;
		bool any_in_scope = false;
		bool named = keep.contains(base, Qt::CaseInsensitive);
		for (Element *element : group.symbols)
		{
			if (keep.contains(element->actualLabel().trimmed(), Qt::CaseInsensitive)) named = true;
			const int index = diagrams.indexOf(element->diagram());
			if (!scope.isEmpty() && !scope.contains(index)) in_scope = false;
			else any_in_scope = true;
			if (element->isFreezeLabel()) locked = true;
			if (!element->elementInformations().value(QStringLiteral("formula")).toString().isEmpty()) formula = true;
		}
		if (!scope.isEmpty() && !any_in_scope) {
			taken.insert(base, base);           //outside the scope, keeps its tag
			continue;
		}
		if (!in_types) {
			taken.insert(base, base);
			continue;
		}

		Device device;
		device.symbols = group.symbols;
		device.old_tag = base;
		device.type = group.type;
		device.sheet = group.first.sheet + 1;
		const DiagramPosition position = diagrams.at(group.first.sheet)->convertPosition(group.first.point);
		device.at = QStringLiteral("%1-%2%3").arg(device.sheet).arg(position.letter()).arg(position.number());
		static const QString word = QStringLiteral("(^|[^A-Za-z0-9])%1([^0-9]|$)");
		const QRegularExpression quoted(word.arg(QRegularExpression::escape(base)));
		for (const auto &note : notes) {
			if (quoted.match(note.second).hasMatch()) {
				device.mentioned << QStringLiteral("sheet %1: %2").arg(note.first + 1)
						    .arg(note.second.left(60).simplified());
			}
		}

		if (named) device.kept = QObject::tr("a name, on the keep list");
		else if (!in_scope) device.kept = QObject::tr("drawn partly outside the sheets in scope");
		else if (locked) device.kept = QObject::tr("locked (frozen label)");
		else if (formula) device.kept = QObject::tr("label comes from a formula");

		if (device.kept.isEmpty())
		{
			const int n = ++counter[group.type];
			device.new_tag = group.type + QString::number(n).rightJustified(width.value(group.type, 1), QLatin1Char('0'));
		}
		else {
			device.new_tag = base;
		}
		result.devices << device;
	}

		//A new tag that another device already holds would merge the two
	for (const Device &device : result.devices) {
		if (taken.contains(device.new_tag) && taken.value(device.new_tag) != device.old_tag) {
			result.duplicates << device.new_tag;
		}
		taken.insert(device.new_tag, device.old_tag);
	}
	QSet<QString> seen;
	for (const Device &device : result.devices) {
		if (seen.contains(device.new_tag)) result.duplicates << device.new_tag;
		seen.insert(device.new_tag);
	}
	result.duplicates.removeDuplicates();
	result.duplicates.sort();
	return result;
}

int apply(QETProject *project, const Plan &plan)
{
	if (!project || !plan.error.isEmpty() || !plan.duplicates.isEmpty()) return -1;
	auto *macro = new QUndoCommand();
	int changed = 0;
	for (const Device &device : plan.devices)
	{
		if (!device.kept.isEmpty() || device.new_tag == device.old_tag) continue;
		++changed;
		for (Element *element : device.symbols)
		{
				//The suffix stays: K01 1/L1 becomes K02 1/L1, SW1A SW3A
			const QString label = element->actualLabel().trimmed();
			const QString suffix = label.mid(device.old_tag.size());
			DiagramContext old_info = element->elementInformations();
			DiagramContext new_info = old_info;
			new_info.addValue(QStringLiteral("label"), device.new_tag + suffix);
			new ChangeElementInformationCommand(element, old_info, new_info, macro);
		}
	}
	if (!changed) {
		delete macro;
		return 0;
	}
	macro->setText(QObject::tr("Renumber %n component(s)", "undo caption", changed));
	project->undoStack()->push(macro);
	return changed;
}

}
