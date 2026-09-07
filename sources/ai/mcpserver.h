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
#ifndef MCPSERVER_H
#define MCPSERVER_H

#include "mcpprotocol.h"

#include <QByteArray>
#include <QHash>
#include <QObject>

class QTcpServer;
class QTcpSocket;

/**
	@brief The McpServer class
	Serves the AI control channel as a Model Context Protocol endpoint from
	inside the running QElectroTech, on the loopback interface only.

	An MCP client (Claude Code, or anything else that speaks the protocol)
	connects to http://127.0.0.1:<port>/mcp and finds every AiCommands
	action as a tool, with a real schema. A call runs on the GUI thread
	against the documents the user has open and the answer travels back in
	the HTTP response — no second process, no response files to poll.

	The default port is 8390; Settings → AI control changes it or turns the
	server off, and --mcp-port= / --no-mcp override that for one launch.
*/
class McpServer : public QObject
{
	Q_OBJECT

	public:
		static const quint16 default_port = 8390;

		explicit McpServer(QObject *parent = nullptr);
		~McpServer() override;

		bool listen(quint16 port, QString &error);
		void close();
		bool isListening() const;
		quint16 port() const;
		QString url() const;

			/// The client-side registration a user pastes into a terminal.
		static QString claudeRegistrationCommand(quint16 port);

	private slots:
		void onNewConnection();
		void onReadyRead();
		void onDisconnected();

	private:
		void processBuffer(QTcpSocket *socket);
		void handleRequest(QTcpSocket *socket,
				   const McpProtocol::HttpRequest &request);
		void respond(QTcpSocket *socket,
			     const McpProtocol::HttpResponse &response);

		QTcpServer *m_server;
		McpProtocol m_protocol;
		QHash<QTcpSocket *, QByteArray> m_buffers;
			/// A request has been queued for this socket and not answered
			/// yet; the next pipelined request waits its turn.
		QHash<QTcpSocket *, bool> m_busy;
};

#endif // MCPSERVER_H
