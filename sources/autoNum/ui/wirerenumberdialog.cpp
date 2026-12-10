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
#include "wirerenumberdialog.h"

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

WireRenumberDialog::WireRenumberDialog(QETProject *project, int current_sheet, QWidget *parent) :
	QDialog(parent),
	m_project(project),
	m_current_sheet(current_sheet),
	m_presets(wirerenumber::presets())
{
	setWindowTitle(tr("Renumber wires"));
	resize(820, 560);

	m_style = new QComboBox(this);
	for (const auto &style : m_presets) {
		m_style->addItem(style.label);
	}
	m_pattern = new QLineEdit(this);
	m_pattern->setToolTip(tr("{n} run counter, {sn} counter within the sheet, {cn} within the "
				 "grid column, {sheet}, {column}, {row}; :k zero-pads to k digits"));
	m_fallback = new QLineEdit(this);
	m_fallback->setToolTip(tr("For potentials that land on no input or output"));
	m_scope = new QComboBox(this);
	m_scope->addItem(tr("Whole project"));
	m_scope->addItem(tr("This sheet only"));

	auto *form = new QFormLayout;
	form->addRow(tr("Style"), m_style);
	form->addRow(tr("Template"), m_pattern);
	form->addRow(tr("Other wires (I/O style)"), m_fallback);
	form->addRow(tr("Scope"), m_scope);

	m_table = new QTableWidget(0, 5, this);
	m_table->setHorizontalHeaderLabels({tr("Now"), tr("New"), tr("At"), tr("From"), tr("Note")});
	m_table->horizontalHeader()->setStretchLastSection(true);
	m_table->setEditTriggers(QAbstractItemView::NoEditTriggers);
	m_table->verticalHeader()->setVisible(false);

	m_summary = new QLabel(tr("Choose a style and press Preview. Nothing changes until Apply."), this);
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

	connect(m_style, QOverload<int>::of(&QComboBox::currentIndexChanged), this, &WireRenumberDialog::styleChosen);
	connect(m_pattern, &QLineEdit::textEdited, this, [this]() { m_apply->setEnabled(false); });
	connect(m_fallback, &QLineEdit::textEdited, this, [this]() { m_apply->setEnabled(false); });
	connect(m_scope, QOverload<int>::of(&QComboBox::currentIndexChanged), this, [this]() { m_apply->setEnabled(false); });
	connect(preview_button, &QPushButton::clicked, this, &WireRenumberDialog::preview);
	connect(m_apply, &QPushButton::clicked, this, &WireRenumberDialog::applyPlan);
	connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::reject);
	styleChosen(0);
}

void WireRenumberDialog::styleChosen(int index)
{
	const auto &style = m_presets.at(index);
	const bool io = !style.io_rules.isEmpty();
	m_pattern->setText(io ? tr("(from the I/O point: Input n -> W2nn, Output n -> W3nn)") : style.pattern);
	m_pattern->setEnabled(!io);
	m_fallback->setText(style.fallback);
	m_fallback->setEnabled(io);
	m_apply->setEnabled(false);
}

wirerenumber::Style WireRenumberDialog::chosenStyle() const
{
	wirerenumber::Style style = m_presets.at(m_style->currentIndex());
	if (style.io_rules.isEmpty()) {
		style.pattern = m_pattern->text();
	}
	style.fallback = m_fallback->text();
	return style;
}

QList<int> WireRenumberDialog::scope() const
{
	if (m_scope->currentIndex() == 1 && m_current_sheet >= 0) {
		return {m_current_sheet};
	}
	return {};
}

void WireRenumberDialog::preview()
{
	m_plan = wirerenumber::plan(m_project, chosenStyle(), scope());
	m_table->setRowCount(0);
	if (!m_plan.error.isEmpty())
	{
		m_summary->setText(QStringLiteral("<span style='color:#b00020'>%1</span>")
				   .arg(m_plan.error.toHtmlEscaped()));
		m_apply->setEnabled(false);
		return;
	}
	int changing = 0, kept = 0;
	m_table->setRowCount(m_plan.changes.size());
	for (int row = 0; row < m_plan.changes.size(); ++row)
	{
		const auto &change = m_plan.changes.at(row);
		const QStringList cells = {change.old_text, change.new_text, change.at, change.from, change.kept};
		for (int column = 0; column < cells.size(); ++column) {
			m_table->setItem(row, column, new QTableWidgetItem(cells.at(column)));
		}
		if (!change.kept.isEmpty()) ++kept;
		else if (change.new_text != change.old_text) ++changing;
	}
	m_table->resizeColumnsToContents();
	QString text = tr("%1 potentials: %2 change, %3 kept.").arg(m_plan.changes.size()).arg(changing).arg(kept);
	if (!m_plan.duplicates.isEmpty()) {
		text += QStringLiteral(" <span style='color:#b00020'>%1 %2</span>")
				.arg(tr("Given to more than one potential:"), m_plan.duplicates.join(QStringLiteral(", ")).toHtmlEscaped());
	}
	m_summary->setText(text);
	m_apply->setEnabled(changing > 0);
}

void WireRenumberDialog::applyPlan()
{
		//Planned again, so what is applied is what the drawing is now
	m_plan = wirerenumber::plan(m_project, chosenStyle(), scope());
	if (!m_plan.error.isEmpty()) {
		preview();
		return;
	}
	const int changed = wirerenumber::apply(m_project, m_plan);
	m_summary->setText(tr("%1 potentials renumbered - Edit > Undo puts them back.").arg(changed));
	accept();
}
