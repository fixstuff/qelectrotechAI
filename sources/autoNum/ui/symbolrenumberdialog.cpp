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
#include "symbolrenumberdialog.h"

#include "../../qetproject.h"

#include <QComboBox>
#include <QDialogButtonBox>
#include <QFormLayout>
#include <QHeaderView>
#include <QLabel>
#include <QLineEdit>
#include <QPushButton>
#include <QTableWidget>
#include <QVBoxLayout>

SymbolRenumberDialog::SymbolRenumberDialog(QETProject *project, int current_sheet, QWidget *parent) :
	QDialog(parent),
	m_project(project),
	m_current_sheet(current_sheet)
{
	setWindowTitle(tr("Renumber components"));
	resize(860, 580);

	m_scope = new QComboBox(this);
	m_scope->addItem(tr("Whole project"));
	m_scope->addItem(tr("This sheet only"));
	m_order = new QLineEdit(this);
	m_order->setPlaceholderText(tr("e.g. 20, 21, 18, 19, 16, 17, 5  (sheet numbers as printed)"));
	m_order->setToolTip(tr("The sheets to count in first, in this order - a section order. "
			       "Sheets not listed follow in their own order."));
	m_types = new QLineEdit(this);
	m_types->setPlaceholderText(tr("e.g. CB, K  (empty = every type)"));
	m_keep = new QLineEdit(this);
	m_keep->setPlaceholderText(tr("e.g. TB24, TB48, TB0V  (names that only look numbered)"));

	auto *form = new QFormLayout;
	form->addRow(tr("Scope"), m_scope);
	form->addRow(tr("Counting order"), m_order);
	form->addRow(tr("Only these types"), m_types);
	form->addRow(tr("Never renumber"), m_keep);

	m_table = new QTableWidget(0, 6, this);
	m_table->setHorizontalHeaderLabels({tr("Now"), tr("New"), tr("Type"), tr("At"),
					    tr("Symbols"), tr("Note")});
	m_table->horizontalHeader()->setStretchLastSection(true);
	m_table->setEditTriggers(QAbstractItemView::NoEditTriggers);
	m_table->verticalHeader()->setVisible(false);

	m_summary = new QLabel(tr("Press Preview. Nothing changes until Apply."), this);
	m_summary->setWordWrap(true);

	auto *buttons = new QDialogButtonBox(QDialogButtonBox::Close, this);
	auto *preview_button = buttons->addButton(tr("Preview"), QDialogButtonBox::ActionRole);
	m_apply = buttons->addButton(tr("Apply"), QDialogButtonBox::AcceptRole);
	m_apply->setEnabled(false);

	auto *layout = new QVBoxLayout(this);
	layout->addLayout(form);
	layout->addWidget(m_table, 1);
	layout->addWidget(m_summary);
	layout->addWidget(buttons);

	for (auto *edit : {m_order, m_types, m_keep}) {
		connect(edit, &QLineEdit::textEdited, this, [this]() { m_apply->setEnabled(false); });
	}
	connect(m_scope, QOverload<int>::of(&QComboBox::currentIndexChanged), this, [this]() { m_apply->setEnabled(false); });
	connect(preview_button, &QPushButton::clicked, this, &SymbolRenumberDialog::preview);
	connect(m_apply, &QPushButton::clicked, this, &SymbolRenumberDialog::applyPlan);
	connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::reject);
}

bool SymbolRenumberDialog::read(QList<int> &sheets, QList<int> &order, QStringList &types,
				QStringList &keep, QString &problem) const
{
	if (m_scope->currentIndex() == 1 && m_current_sheet >= 0) {
		sheets << m_current_sheet;
	}
	const int count = m_project->diagrams().size();
	for (const QString &part : m_order->text().split(QLatin1Char(','), Qt::SkipEmptyParts))
	{
		bool ok = false;
		const int printed = part.trimmed().toInt(&ok);
		if (!ok || printed < 1 || printed > count) {
			problem = tr("\"%1\" is not a sheet number (1 to %2)").arg(part.trimmed()).arg(count);
			return false;
		}
		order << printed - 1;
	}
	for (const QString &part : m_types->text().split(QLatin1Char(','), Qt::SkipEmptyParts)) {
		types << part.trimmed().toUpper();
	}
	for (const QString &part : m_keep->text().split(QLatin1Char(','), Qt::SkipEmptyParts)) {
		keep << part.trimmed();
	}
	return true;
}

void SymbolRenumberDialog::preview()
{
	QList<int> sheets, order;
	QStringList types, keep;
	QString problem;
	m_table->setRowCount(0);
	m_apply->setEnabled(false);
	if (!read(sheets, order, types, keep, problem)) {
		m_summary->setText(QStringLiteral("<span style='color:#b00020'>%1</span>").arg(problem.toHtmlEscaped()));
		return;
	}
	m_plan = symbolrenumber::plan(m_project, sheets, order, types, keep);
	if (!m_plan.error.isEmpty()) {
		m_summary->setText(QStringLiteral("<span style='color:#b00020'>%1</span>").arg(m_plan.error.toHtmlEscaped()));
		return;
	}
	int changing = 0, kept = 0;
	m_table->setRowCount(m_plan.devices.size());
	for (int row = 0; row < m_plan.devices.size(); ++row)
	{
		const auto &device = m_plan.devices.at(row);
		QString note = device.kept;
		if (!device.mentioned.isEmpty()) {
			note += (note.isEmpty() ? QString() : QStringLiteral("; "))
				+ tr("quoted in notes: %1").arg(device.mentioned.join(QStringLiteral(" | ")));
		}
		const QStringList cells = {device.old_tag, device.new_tag, device.type, device.at,
					   QString::number(device.symbols.size()), note};
		for (int column = 0; column < cells.size(); ++column) {
			m_table->setItem(row, column, new QTableWidgetItem(cells.at(column)));
		}
		if (!device.kept.isEmpty()) ++kept;
		else if (device.new_tag != device.old_tag) ++changing;
	}
	m_table->resizeColumnsToContents();
	QString text = tr("%1 devices: %2 change, %3 kept.").arg(m_plan.devices.size()).arg(changing).arg(kept);
	if (!m_plan.duplicates.isEmpty()) {
		text += QStringLiteral(" <span style='color:#b00020'>%1 %2</span>")
				.arg(tr("Cannot apply - these tags would belong to two devices:"),
				     m_plan.duplicates.join(QStringLiteral(", ")).toHtmlEscaped());
	}
	m_summary->setText(text);
	m_apply->setEnabled(changing > 0 && m_plan.duplicates.isEmpty());
}

void SymbolRenumberDialog::applyPlan()
{
		//Planned again, so what is applied is what the drawing is now
	QList<int> sheets, order;
	QStringList types, keep;
	QString problem;
	if (!read(sheets, order, types, keep, problem)) {
		preview();
		return;
	}
	m_plan = symbolrenumber::plan(m_project, sheets, order, types, keep);
	if (symbolrenumber::apply(m_project, m_plan) < 0) {
		preview();
		return;
	}
	accept();
}
