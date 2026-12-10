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
#ifndef WIRERENUMBERDIALOG_H
#define WIRERENUMBERDIALOG_H

#include "../wirerenumber.h"

#include <QDialog>

class QComboBox;
class QLabel;
class QLineEdit;
class QPushButton;
class QTableWidget;
class QETProject;

/**
	Project > Renumber wires: pick a numbering style, preview every
	potential old -> new, apply as one undo step. The engine is
	wirerenumber, shared with the AI channel's renumber_wires.
*/
class WireRenumberDialog : public QDialog
{
	Q_OBJECT

	public:
		WireRenumberDialog(QETProject *project, int current_sheet, QWidget *parent = nullptr);

	private:
		void styleChosen(int index);
		void preview();
		void applyPlan();
		wirerenumber::Style chosenStyle() const;
		QList<int> scope() const;

		QETProject *m_project;
		int m_current_sheet;
		QList<wirerenumber::Style> m_presets;
		wirerenumber::Plan m_plan;

		QComboBox *m_style;
		QLineEdit *m_pattern;
		QLineEdit *m_fallback;
		QComboBox *m_scope;
		QTableWidget *m_table;
		QLabel *m_summary;
		QPushButton *m_apply;
};

#endif // WIRERENUMBERDIALOG_H
