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
#ifndef SYMBOLRENUMBER_H
#define SYMBOLRENUMBER_H

#include <QList>
#include <QString>
#include <QStringList>

class Element;
class QETProject;

/**
	Renumber device tags in their CURRENT style: keep each device's type
	code and format, recount the numbers in drawing order, as one undo
	step. The editor's "Renumber components" dialog and the AI channel's
	renumber_symbols both go through here.

	A tag is TYPE + NUMBER + suffix, the number straight after the letters:
	CB05, K03, SW12A. Everything drawn under one base tag is ONE device and
	moves together - its sections (FMD-style split symbols), a coil and its
	contacts, a net arrow labelled after it ("K01 1/L1" becomes "K02 1/L1").
	A tag that is not shaped like that (FMD-P1, Encoder 1, TBPE-1, 24V) is
	not a numbered device and is left alone.

	Numbers are recounted per type, in drawing order: the sheets in the
	order given (a section order such as A, B, C),
	then row, then x of the device's first symbol. Each type keeps its
	zero-padding (CB01 stays two digits, SW1A stays unpadded).
*/
namespace symbolrenumber
{
	struct Device
	{
		QList<Element *> symbols;
		QString old_tag;          ///< the base tag, e.g. K01
		QString new_tag;
		QString type;             ///< e.g. K
		int sheet = 0;            ///< 1-based, where the device starts
		QString at;               ///< e.g. "16-C11"
		QString kept;             ///< empty, or why it is not renumbered
		QStringList mentioned;    ///< free texts that quote the old tag
	};

	struct Plan
	{
		QList<Device> devices;    ///< every numbered device in scope, in order
		QStringList duplicates;   ///< new tags that collide - apply refuses
		QString error;
	};

	/**
		@param sheets : 0-based sheet indexes in scope; empty = every sheet
		@param order : the sheet order to count in; sheets left out follow
		in their own order
		@param types : only these type codes; empty = every type
		@param keep : tags never renumbered - NAMES that only look numbered,
		such as voltage banks TB24, TB48, TB0V (matched against the base tag
		and against each symbol's whole label)
	*/
	Plan plan(QETProject *project, const QList<int> &sheets = {},
		  const QList<int> &order = {}, const QStringList &types = {},
		  const QStringList &keep = {});

	/// Apply as ONE undo step. Refuses (returns -1) when the plan has
	/// duplicates or an error; otherwise returns how many devices changed.
	int apply(QETProject *project, const Plan &plan);
}

#endif // SYMBOLRENUMBER_H
