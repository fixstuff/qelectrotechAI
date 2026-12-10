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
#include "mcpserver.h"

#include "../qetversion.h"
#include "aicommands.h"

#include <QDebug>
#include <QHostAddress>
#include <QPointer>
#include <QTcpServer>
#include <QTcpSocket>

namespace {

	//What a client is told at initialize. This is the one place the whole
	//workflow is explained to the model, so it carries the rules that were
	//learned the hard way, not just the mechanics.
QString instructions()
{
	return QStringLiteral(
		"You are driving a live QElectroTech electrical schematic editor. "
		"Every tool acts on the projects the user has open right now, on the "
		"GUI thread. Drawing changes land on the project's undo stack; sheet and "
		"project setup (add_sheet, set_sheet, duplicate_sheet, move_sheet, "
		"delete_sheet, project_defaults) does not and cannot be undone.\n\n"
		"Workflow this channel is built for: you do project and sheet setup "
		"and place the symbols, the user moves them and draws the wires, then "
		"you come back to label, number and tabulate what they built. "
		"Start with list_projects, then list_sheets and list_symbols to see "
		"what is there; use render_sheet to look at a sheet.\n\n"
		"Rules: wires must not run over components — list_symbols gives each "
		"symbol's bounding_rect and list_wires gives each wire's path, so "
		"check for a segment crossing a rectangle rather than eyeballing a "
		"picture. Find text collisions the same way, from the x/y/width/height "
		"each text reports. Use batch for anything more than a few commands. "
		"Link sheet-reference arrow pairs with link_symbols BEFORE drawing any "
		"wire between them. Set info.formula (not info.label) for "
		"position-derived tags such as Q%c%l. What is placed can be removed: "
		"delete_symbols (with every wire on them), delete_wires, delete_texts, "
		"delete_tables, delete_images — each all-or-nothing, so an unknown id "
		"deletes nothing. Coordinates are sheet scene units; add_symbol snaps "
		"to the grid unless told not to.");
}

}

McpServer::McpServer(QObject *parent) :
	QObject(parent),
	m_server(new QTcpServer(this)),
	m_protocol(QStringLiteral("qelectrotech"),
		   QetVersion::displayedVersion(),
		   instructions(),
		   AiCommands::toolSpecs(),
		   [](const QJsonObject &command, QJsonObject &result, QString &error) {
			   const bool ok = AiCommands::execute(command, result, error);
			   const QString action = command.value(QStringLiteral("action")).toString();
			   if (ok) {
				   qInfo() << "McpServer:" << action << "OK";
			   } else {
				   qWarning() << "McpServer:" << action << "failed:" << error;
			   }
			   return ok;
		   },
		   &AiCommands::canonicalAction)
{
	connect(m_server, &QTcpServer::newConnection,
		this, &McpServer::onNewConnection);
}

McpServer::~McpServer()
{
	close();
}

bool McpServer::listen(quint16 port, QString &error)
{
	error.clear();
	if (m_server->isListening()) {
		close();
	}
		//Loopback only. This channel edits the user's drawings; it is for
		//software on this machine, never for the network.
	if (!m_server->listen(QHostAddress::LocalHost, port))
	{
		error = m_server->errorString();
		return false;
	}
	return true;
}

void McpServer::close()
{
	m_server->close();
	const QList<QTcpSocket *> sockets = m_buffers.keys();
	for (QTcpSocket *socket : sockets) {
		socket->disconnectFromHost();
	}
}

bool McpServer::isListening() const
{
	return m_server->isListening();
}

quint16 McpServer::port() const
{
	return m_server->serverPort();
}

QString McpServer::url() const
{
	return QStringLiteral("http://127.0.0.1:%1/mcp").arg(port());
}

QString McpServer::claudeRegistrationCommand(quint16 port)
{
	return QStringLiteral("claude mcp add --transport http --scope user "
			      "qelectrotech http://127.0.0.1:%1/mcp").arg(port);
}

void McpServer::onNewConnection()
{
	while (QTcpSocket *socket = m_server->nextPendingConnection())
	{
		m_buffers.insert(socket, QByteArray());
		m_busy.insert(socket, false);
		connect(socket, &QTcpSocket::readyRead, this, &McpServer::onReadyRead);
		connect(socket, &QTcpSocket::disconnected, this, &McpServer::onDisconnected);
	}
}

void McpServer::onReadyRead()
{
	QTcpSocket *socket = qobject_cast<QTcpSocket *>(sender());
	if (!socket || !m_buffers.contains(socket)) {
		return;
	}
	m_buffers[socket] += socket->readAll();
	processBuffer(socket);
}

void McpServer::onDisconnected()
{
	QTcpSocket *socket = qobject_cast<QTcpSocket *>(sender());
	if (!socket) {
		return;
	}
	m_buffers.remove(socket);
	m_busy.remove(socket);
	socket->deleteLater();
}

/**
	@brief McpServer::processBuffer
	Take the next complete request off the socket's buffer and queue it.
	One request per socket is in flight at a time, so pipelined requests
	are answered in order.
*/
void McpServer::processBuffer(QTcpSocket *socket)
{
	if (!m_buffers.contains(socket) || m_busy.value(socket)) {
		return;
	}

	McpProtocol::HttpRequest request;
	int error_status = 400;
	QString error;
	switch (McpProtocol::parseRequest(m_buffers[socket], request, error_status, error))
	{
		case McpProtocol::Incomplete:
			return;

		case McpProtocol::Malformed:
		{
			McpProtocol::HttpResponse response;
			response.status = error_status;
			response.content_type = QStringLiteral("text/plain");
			response.body = error.toUtf8() + '\n';
			response.close = true;
			m_buffers[socket].clear();
			respond(socket, response);
			return;
		}

		case McpProtocol::Complete:
			break;
	}

		//The request runs from the event loop, not from inside this socket's
		//readyRead emission. A command that spins a nested event loop (a
		//dialog, a long load) would otherwise re-enter the socket machinery
		//under this very handler — the crash the --ai-cmd path hit before
		//it was given the same treatment.
	m_busy[socket] = true;
	QPointer<QTcpSocket> guard(socket);
	QMetaObject::invokeMethod(this, [this, guard, request]() {
		if (!guard) {
			return;
		}
		handleRequest(guard.data(), request);
	}, Qt::QueuedConnection);
}

void McpServer::handleRequest(QTcpSocket *socket,
			      const McpProtocol::HttpRequest &request)
{
	const McpProtocol::HttpResponse response = m_protocol.handle(request);
	if (!m_buffers.contains(socket)) {
		return; // the client went away while the command ran
	}
	m_busy[socket] = false;
	respond(socket, response);
	if (!response.close) {
		processBuffer(socket);
	}
}

void McpServer::respond(QTcpSocket *socket,
			const McpProtocol::HttpResponse &response)
{
	socket->write(McpProtocol::serialize(response));
	if (response.close) {
			//disconnectFromHost() waits for the pending write to drain.
		socket->disconnectFromHost();
	}
}
