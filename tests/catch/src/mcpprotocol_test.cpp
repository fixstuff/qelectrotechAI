#include "../../../sources/ai/mcpprotocol.h"

#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>

#include <catch2/catch.hpp>

namespace {

QJsonArray sampleTools()
{
	QJsonObject echo_schema;
	echo_schema[QStringLiteral("type")] = QStringLiteral("object");
	QJsonObject echo;
	echo[QStringLiteral("name")] = QStringLiteral("echo");
	echo[QStringLiteral("description")] = QStringLiteral("echoes its arguments");
	echo[QStringLiteral("inputSchema")] = echo_schema;

	QJsonObject picture = echo;
	picture[QStringLiteral("name")] = QStringLiteral("picture");
	QJsonObject failing = echo;
	failing[QStringLiteral("name")] = QStringLiteral("failing");

	return QJsonArray{echo, picture, failing};
}

	//A stand-in for AiCommands::execute: echo returns its arguments,
	//picture returns an image, failing fails with a reason.
bool stubExecutor(const QJsonObject &command, QJsonObject &result, QString &error)
{
	const QString action = command.value(QStringLiteral("action")).toString();
	if (action == QLatin1String("echo"))
	{
		result = command;
		return true;
	}
	if (action == QLatin1String("picture"))
	{
		result[QStringLiteral("png_base64")] = QStringLiteral("iVBORw0KGgo=");
		result[QStringLiteral("width")] = 1;
		return true;
	}
	error = QStringLiteral("no diagram editor is open");
	return false;
}

McpProtocol protocol()
{
	return McpProtocol(QStringLiteral("test-server"),
			   QStringLiteral("1.2.3"),
			   QStringLiteral("be nice"),
			   sampleTools(),
			   stubExecutor);
}

QByteArray httpPost(const QByteArray &body, const QByteArray &extra_headers = QByteArray())
{
	return "POST /mcp HTTP/1.1\r\nHost: 127.0.0.1\r\nContent-Type: application/json\r\n"
			+ extra_headers
			+ "Content-Length: " + QByteArray::number(body.size()) + "\r\n\r\n" + body;
}

QJsonObject rpc(const char *method, int id, const QJsonObject &params = QJsonObject())
{
	QJsonObject request;
	request[QStringLiteral("jsonrpc")] = QStringLiteral("2.0");
	request[QStringLiteral("id")] = id;
	request[QStringLiteral("method")] = QString::fromLatin1(method);
	if (!params.isEmpty()) {
		request[QStringLiteral("params")] = params;
	}
	return request;
}

QJsonObject bodyObject(const McpProtocol::HttpResponse &response)
{
	return QJsonDocument::fromJson(response.body).object();
}

}

TEST_CASE("McpProtocol parses one request off a buffer and leaves the rest", "[mcp]")
{
	QByteArray buffer = httpPost("{\"a\":1}") + "GET /health HTTP/1.1\r\n\r\n";
	McpProtocol::HttpRequest request;
	int status = 0;
	QString error;

	REQUIRE(McpProtocol::parseRequest(buffer, request, status, error) == McpProtocol::Complete);
	CHECK(request.method == "POST");
	CHECK(request.path == "/mcp");
	CHECK(request.body == "{\"a\":1}");
	CHECK(request.header(QStringLiteral("Content-Type")) == "application/json");

	REQUIRE(McpProtocol::parseRequest(buffer, request, status, error) == McpProtocol::Complete);
	CHECK(request.method == "GET");
	CHECK(request.path == "/health");
	CHECK(request.body.isEmpty());
	CHECK(buffer.isEmpty());
}

TEST_CASE("McpProtocol waits for a partial request", "[mcp]")
{
	const QByteArray full = httpPost("{\"jsonrpc\":\"2.0\",\"id\":1,\"method\":\"ping\"}");
	McpProtocol::HttpRequest request;
	int status = 0;
	QString error;

	QByteArray head_only = full.left(20);
	CHECK(McpProtocol::parseRequest(head_only, request, status, error) == McpProtocol::Incomplete);

	QByteArray body_cut = full.left(full.size() - 5);
	CHECK(McpProtocol::parseRequest(body_cut, request, status, error) == McpProtocol::Incomplete);
	CHECK(body_cut.size() == full.size() - 5); // nothing consumed
}

TEST_CASE("McpProtocol refuses what it cannot parse, with the right status", "[mcp]")
{
	McpProtocol::HttpRequest request;
	int status = 0;
	QString error;

	QByteArray garbage = "hello\r\n\r\n";
	CHECK(McpProtocol::parseRequest(garbage, request, status, error) == McpProtocol::Malformed);
	CHECK(status == 400);

	QByteArray chunked = "POST /mcp HTTP/1.1\r\nTransfer-Encoding: chunked\r\n\r\n";
	CHECK(McpProtocol::parseRequest(chunked, request, status, error) == McpProtocol::Malformed);
	CHECK(status == 411);

	QByteArray huge = "POST /mcp HTTP/1.1\r\nContent-Length: 999999999\r\n\r\n";
	CHECK(McpProtocol::parseRequest(huge, request, status, error) == McpProtocol::Malformed);
	CHECK(status == 413);

	QByteArray endless(70 * 1024, 'x');
	CHECK(McpProtocol::parseRequest(endless, request, status, error) == McpProtocol::Malformed);
	CHECK(status == 431);
}

TEST_CASE("McpProtocol serializes a response with Content-Length", "[mcp]")
{
	McpProtocol::HttpResponse response;
	response.body = "{}";
	const QByteArray bytes = McpProtocol::serialize(response);
	CHECK(bytes.startsWith("HTTP/1.1 200 OK\r\n"));
	CHECK(bytes.contains("Content-Length: 2\r\n"));
	CHECK(bytes.contains("Content-Type: application/json\r\n"));
	CHECK(bytes.contains("Connection: keep-alive\r\n"));
	CHECK(bytes.endsWith("\r\n\r\n{}"));

	McpProtocol::HttpResponse accepted;
	accepted.status = 202;
	const QByteArray empty = McpProtocol::serialize(accepted);
	CHECK(empty.startsWith("HTTP/1.1 202 Accepted\r\n"));
	CHECK(empty.contains("Content-Length: 0\r\n"));
	CHECK(!empty.contains("Content-Type"));
}

TEST_CASE("McpProtocol initialize negotiates the protocol version", "[mcp]")
{
	const McpProtocol server = protocol();
	bool has_response = false;

	QJsonObject params;
	params[QStringLiteral("protocolVersion")] = QStringLiteral("2025-03-26");
	QJsonObject reply = server.handleJsonRpc(rpc("initialize", 1, params), has_response).toObject();
	REQUIRE(has_response);
	QJsonObject result = reply.value(QStringLiteral("result")).toObject();
	CHECK(result.value(QStringLiteral("protocolVersion")).toString() == "2025-03-26");
	CHECK(result.value(QStringLiteral("serverInfo")).toObject().value(QStringLiteral("name")).toString() == "test-server");
	CHECK(result.value(QStringLiteral("serverInfo")).toObject().value(QStringLiteral("version")).toString() == "1.2.3");
	CHECK(result.value(QStringLiteral("instructions")).toString() == "be nice");
	CHECK(result.value(QStringLiteral("capabilities")).toObject().contains(QStringLiteral("tools")));

	params[QStringLiteral("protocolVersion")] = QStringLiteral("2099-01-01");
	reply = server.handleJsonRpc(rpc("initialize", 2, params), has_response).toObject();
	result = reply.value(QStringLiteral("result")).toObject();
	CHECK(result.value(QStringLiteral("protocolVersion")).toString() == "2025-06-18");
}

TEST_CASE("McpProtocol answers nothing to notifications", "[mcp]")
{
	const McpProtocol server = protocol();
	bool has_response = true;

	QJsonObject notification;
	notification[QStringLiteral("jsonrpc")] = QStringLiteral("2.0");
	notification[QStringLiteral("method")] = QStringLiteral("notifications/initialized");
	server.handleJsonRpc(notification, has_response);
	CHECK(!has_response);

	McpProtocol::HttpRequest request;
	request.method = QStringLiteral("POST");
	request.path = QStringLiteral("/mcp");
	request.body = QJsonDocument(notification).toJson(QJsonDocument::Compact);
	const McpProtocol::HttpResponse response = server.handle(request);
	CHECK(response.status == 202);
	CHECK(response.body.isEmpty());
}

TEST_CASE("McpProtocol lists the tools it was given", "[mcp]")
{
	const McpProtocol server = protocol();
	bool has_response = false;
	const QJsonObject reply = server.handleJsonRpc(rpc("tools/list", 3), has_response).toObject();
	REQUIRE(has_response);
	const QJsonArray tools = reply.value(QStringLiteral("result")).toObject().value(QStringLiteral("tools")).toArray();
	REQUIRE(tools.size() == 3);
	CHECK(tools.at(0).toObject().value(QStringLiteral("name")).toString() == "echo");
	CHECK(tools.at(0).toObject().contains(QStringLiteral("inputSchema")));
}

TEST_CASE("McpProtocol tools/call runs the executor with action added", "[mcp]")
{
	const McpProtocol server = protocol();
	bool has_response = false;

	QJsonObject arguments;
	arguments[QStringLiteral("x")] = 10;
	QJsonObject params;
	params[QStringLiteral("name")] = QStringLiteral("echo");
	params[QStringLiteral("arguments")] = arguments;

	const QJsonObject reply = server.handleJsonRpc(rpc("tools/call", 4, params), has_response).toObject();
	REQUIRE(has_response);
	const QJsonObject result = reply.value(QStringLiteral("result")).toObject();
	CHECK(result.value(QStringLiteral("isError")).toBool() == false);
	const QJsonArray content = result.value(QStringLiteral("content")).toArray();
	REQUIRE(content.size() == 1);
	CHECK(content.at(0).toObject().value(QStringLiteral("type")).toString() == "text");
	const QJsonObject echoed = QJsonDocument::fromJson(
				content.at(0).toObject().value(QStringLiteral("text")).toString().toUtf8()).object();
	CHECK(echoed.value(QStringLiteral("action")).toString() == "echo");
	CHECK(echoed.value(QStringLiteral("x")).toInt() == 10);
}

TEST_CASE("McpProtocol reports a failed command as an isError result", "[mcp]")
{
	const McpProtocol server = protocol();
	bool has_response = false;
	QJsonObject params;
	params[QStringLiteral("name")] = QStringLiteral("failing");

	const QJsonObject reply = server.handleJsonRpc(rpc("tools/call", 5, params), has_response).toObject();
	CHECK(!reply.contains(QStringLiteral("error")));
	const QJsonObject result = reply.value(QStringLiteral("result")).toObject();
	CHECK(result.value(QStringLiteral("isError")).toBool() == true);
	CHECK(result.value(QStringLiteral("content")).toArray().at(0).toObject()
	      .value(QStringLiteral("text")).toString() == "no diagram editor is open");
}

TEST_CASE("McpProtocol resolves a legacy tool name through the alias resolver", "[mcp]")
{
	const McpProtocol server(QStringLiteral("test-server"), QStringLiteral("1"), QString(),
				 sampleTools(), stubExecutor,
				 [](const QString &name) {
					 return name == QLatin1String("old_echo") ? QStringLiteral("echo") : name;
				 });
	bool has_response = false;
	QJsonObject arguments;
	arguments[QStringLiteral("x")] = 1;
	QJsonObject params;
	params[QStringLiteral("name")] = QStringLiteral("old_echo");
	params[QStringLiteral("arguments")] = arguments;

	const QJsonObject reply = server.handleJsonRpc(rpc("tools/call", 8, params), has_response).toObject();
	REQUIRE(!reply.contains(QStringLiteral("error")));
	const QJsonObject result = reply.value(QStringLiteral("result")).toObject();
	CHECK(result.value(QStringLiteral("isError")).toBool() == false);
		//The executor sees the CURRENT name as the action.
	const QJsonObject echoed = QJsonDocument::fromJson(
				result.value(QStringLiteral("content")).toArray().at(0).toObject()
				.value(QStringLiteral("text")).toString().toUtf8()).object();
	CHECK(echoed.value(QStringLiteral("action")).toString() == "echo");

		//A name the resolver does not know is still unknown.
	params[QStringLiteral("name")] = QStringLiteral("nope");
	const QJsonObject unknown = server.handleJsonRpc(rpc("tools/call", 9, params), has_response).toObject();
	CHECK(unknown.value(QStringLiteral("error")).toObject().value(QStringLiteral("code")).toInt() == -32602);
}

TEST_CASE("McpProtocol rejects an unknown tool as invalid params", "[mcp]")
{
	const McpProtocol server = protocol();
	bool has_response = false;
	QJsonObject params;
	params[QStringLiteral("name")] = QStringLiteral("nope");

	const QJsonObject reply = server.handleJsonRpc(rpc("tools/call", 6, params), has_response).toObject();
	REQUIRE(reply.contains(QStringLiteral("error")));
	CHECK(reply.value(QStringLiteral("error")).toObject().value(QStringLiteral("code")).toInt() == -32602);
}

TEST_CASE("McpProtocol turns png_base64 into an image content block", "[mcp]")
{
	const McpProtocol server = protocol();
	bool has_response = false;
	QJsonObject params;
	params[QStringLiteral("name")] = QStringLiteral("picture");

	const QJsonObject reply = server.handleJsonRpc(rpc("tools/call", 7, params), has_response).toObject();
	const QJsonArray content = reply.value(QStringLiteral("result")).toObject().value(QStringLiteral("content")).toArray();
	REQUIRE(content.size() == 2);
	CHECK(content.at(0).toObject().value(QStringLiteral("type")).toString() == "image");
	CHECK(content.at(0).toObject().value(QStringLiteral("data")).toString() == "iVBORw0KGgo=");
	CHECK(content.at(0).toObject().value(QStringLiteral("mimeType")).toString() == "image/png");
		//The text block keeps the rest of the result, without the blob.
	const QString text = content.at(1).toObject().value(QStringLiteral("text")).toString();
	CHECK(text.contains("\"width\":1"));
	CHECK(!text.contains("png_base64"));
}

TEST_CASE("McpProtocol handles a batch and drops its notifications", "[mcp]")
{
	const McpProtocol server = protocol();
	bool has_response = false;

	QJsonObject notification;
	notification[QStringLiteral("jsonrpc")] = QStringLiteral("2.0");
	notification[QStringLiteral("method")] = QStringLiteral("notifications/initialized");

	const QJsonArray batch{rpc("ping", 10), notification, rpc("tools/list", 11)};
	const QJsonValue reply = server.handleJsonRpc(batch, has_response);
	REQUIRE(has_response);
	REQUIRE(reply.isArray());
	REQUIRE(reply.toArray().size() == 2);
	CHECK(reply.toArray().at(0).toObject().value(QStringLiteral("id")).toInt() == 10);
	CHECK(reply.toArray().at(1).toObject().value(QStringLiteral("id")).toInt() == 11);
}

TEST_CASE("McpProtocol answers unknown methods and bad JSON-RPC with errors", "[mcp]")
{
	const McpProtocol server = protocol();
	bool has_response = false;

	QJsonObject reply = server.handleJsonRpc(rpc("resources/read", 20), has_response).toObject();
	CHECK(reply.value(QStringLiteral("error")).toObject().value(QStringLiteral("code")).toInt() == -32601);

	QJsonObject wrong_version = rpc("ping", 21);
	wrong_version[QStringLiteral("jsonrpc")] = QStringLiteral("1.0");
	reply = server.handleJsonRpc(wrong_version, has_response).toObject();
	CHECK(reply.value(QStringLiteral("error")).toObject().value(QStringLiteral("code")).toInt() == -32600);

		//Lists that are not offered come back empty rather than as errors.
	reply = server.handleJsonRpc(rpc("prompts/list", 22), has_response).toObject();
	CHECK(reply.value(QStringLiteral("result")).toObject().value(QStringLiteral("prompts")).toArray().isEmpty());
}

TEST_CASE("McpProtocol HTTP routing", "[mcp]")
{
	const McpProtocol server = protocol();
	McpProtocol::HttpRequest request;

	request.method = QStringLiteral("POST");
	request.path = QStringLiteral("/mcp");
	request.body = "this is not json";
	McpProtocol::HttpResponse response = server.handle(request);
	CHECK(response.status == 400);
	CHECK(bodyObject(response).value(QStringLiteral("error")).toObject().value(QStringLiteral("code")).toInt() == -32700);

	request.body = QJsonDocument(rpc("ping", 30)).toJson(QJsonDocument::Compact);
	response = server.handle(request);
	CHECK(response.status == 200);
	CHECK(response.content_type == "application/json");
	CHECK(bodyObject(response).value(QStringLiteral("id")).toInt() == 30);

	request.method = QStringLiteral("GET");
	response = server.handle(request);
	CHECK(response.status == 405);
	CHECK(response.headers.value(QStringLiteral("Allow")).contains("POST"));

	request.method = QStringLiteral("DELETE");
	response = server.handle(request);
	CHECK(response.status == 200);

	request.method = QStringLiteral("GET");
	request.path = QStringLiteral("/health");
	response = server.handle(request);
	CHECK(response.status == 200);
	CHECK(response.body.contains("tools: 3"));

	request.path = QStringLiteral("/elsewhere");
	response = server.handle(request);
	CHECK(response.status == 404);

	request.method = QStringLiteral("POST");
	request.path = QStringLiteral("/mcp");
	request.headers.insert(QStringLiteral("connection"), QStringLiteral("close"));
	response = server.handle(request);
	CHECK(response.close);
}

TEST_CASE("McpProtocol refuses a foreign Origin (DNS rebinding)", "[mcp]")
{
	const McpProtocol server = protocol();
	McpProtocol::HttpRequest request;
	request.method = QStringLiteral("POST");
	request.path = QStringLiteral("/mcp");
	request.body = QJsonDocument(rpc("ping", 40)).toJson(QJsonDocument::Compact);

	request.headers.insert(QStringLiteral("origin"), QStringLiteral("http://evil.example"));
	CHECK(server.handle(request).status == 403);

	request.headers.insert(QStringLiteral("origin"), QStringLiteral("http://localhost:3000"));
	CHECK(server.handle(request).status == 200);

	request.headers.insert(QStringLiteral("origin"), QStringLiteral("http://127.0.0.1"));
	CHECK(server.handle(request).status == 200);
}
