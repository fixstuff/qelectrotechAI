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
#ifndef SYMBOLRENUMBERDIALOG_H
#define SYMBOLRENUMBERDIALOG_H

#include "../symbolrenumber.h"

#include <QDialog>

class QComboBox;
class QLabel;
class QLineEdit;
class QPushButton;
class QTableWidget;
class QETProject;

/**
	Project > Renumber components: recount device tags in their current
	style, preview every device old -> new, apply as one undo step. The
	engine is symbolrenumber, shared with the AI channel's renumber_symbols.
*/
class SymbolRenumberDialog : public QDialog
{
	Q_OBJECT

	public:
		SymbolRenumberDialog(QETProject *project, int current_sheet, QWidget *parent = nullptr);

	private:
		void preview();
		void applyPlan();
		bool read(QList<int> &sheets, QList<int> &order, QStringList &types, QStringList &keep, QString &problem) const;

		QETProject *m_project;
		int m_current_sheet;
		symbolrenumber::Plan m_plan;

		QComboBox *m_scope;
		QLineEdit *m_order;
		QLineEdit *m_types;
		QLineEdit *m_keep;
		QTableWidget *m_table;
		QLabel *m_summary;
		QPushButton *m_apply;
};

#endif // SYMBOLRENUMBERDIALOG_H
