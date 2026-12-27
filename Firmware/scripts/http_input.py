# Patch only build-local copies of the pinned core's header-only server.
# A stock parser, including a partially applied patch, must never ship.
import hashlib
import os
from pathlib import Path

from typing import TYPE_CHECKING, Any

if TYPE_CHECKING:
    env: Any
else:
    Import("env")


def replace(text, old, new, count=1):
    if text.count(old) != count:
        raise RuntimeError("unrecognized web server: " + old)
    return text.replace(old, new)


def service(text):
    text = replace(text, "_currentClient = client;", "HttpInput::head.reset();\n    _currentClient = client;")
    # With another request waiting, the core drops a connection that has sent
    # nothing for 30 ms. Wi-Fi can be slower: allow for one lost packet.
    text = replace(text, "timeSinceChange > HTTP_MAX_DATA_AVAILABLE_WAIT", "timeSinceChange > 500")
    # Once the peer has closed, write() sends nothing more, but the core still
    # tries for a second per piece and holds the main loop. A peer that closed
    # only its sending side looks the same and gets nothing either way.
    text = replace(text, "size_t sent = StreamConstPtr(header).sendAll(&_currentClient);",
                   "size_t sent = _currentClient.status() == CLOSED ? 0 : StreamConstPtr(header).sendAll(&_currentClient);")
    text = replace(text, "ssize_t sent = content->sendSize(&_currentClient, content_length);",
                   "ssize_t sent = _currentClient.status() == CLOSED ? 0 : content->sendSize(&_currentClient, content_length);")
    # A peer can vanish halfway through its head. Return the buffer then too.
    text = replace(text, "    _currentClient = ClientType();\n", "    _currentClient = ClientType();\n    HttpInput::head.reset();\n")
    return replace(text, """if (_currentClient.available()) {
        switch (_parseRequest(_currentClient))""", """if (_currentClient.available() || HttpInput::head.wire) {
        int state = HttpInput::head.poll(_currentClient);
        if (!state) return;
        if (state != 1) HttpInput::refuse(_currentClient, state);
        auto result = state == 1 ? _parseRequest(_currentClient) : CLIENT_MUST_STOP;
        HttpInput::head.reset();
        switch (result)""")


def parse(text):
    text = replace(text, r"String req = client.readStringUntil('\r');", """String req;
  if (!HttpInput::head.readLine(req)) return CLIENT_MUST_STOP;""")
    text = replace(text, r"  client.readStringUntil('\n');" + "\n  //reset header value", "  //reset header value")
    text = replace(text, r"""req = client.readStringUntil('\r');
      client.readStringUntil('\n');""", "if (!HttpInput::head.readLine(req)) return CLIENT_MUST_STOP;", 2)
    # The core's timeout restarts on every byte. Read plain bodies like forms.
    text = replace(text, "!readBytesWithTimeout<ServerType>(client, contentLength, plainBuf, HTTP_MAX_POST_WAIT)",
                   "!HttpInput::Form<ClientType>{client, contentLength}.readAll(plainBuf)")
    # Return up to 4 KB before the arguments are decoded or a file arrives.
    text = replace(text, "  _currentUri = url;\n", "  _currentUri = url;\n  req = String();\n")
    # Don't silently truncate the combined query/body if concat fails.
    text = replace(text, """        if (searchStr.length())
          searchStr += '&';
        searchStr += plainBuf;""", """        if ((searchStr.length() && !searchStr.concat("&")) ||
            !searchStr.concat(plainBuf.c_str(), plainBuf.length())) return CLIENT_MUST_STOP;""")
    # Count with the core's own separator/empty-key rules. Don't take a
    # reference into the not-yet-allocated array on the counting pass.
    text = replace(text, "  if (_hook)", """  if (_parseArgumentsPrivate(searchStr, nullptr) > WEBSERVER_MAX_POST_ARGS) {
    HttpInput::refuse(client, 414);
    return CLIENT_MUST_STOP;
  }
  if (_hook)""")
    text = replace(text, "_parseArgumentsPrivate(data, nullArgHandler());", """_parseArgumentsPrivate(data, nullptr);
  _currentArgsHavePlain = 0;
  _currentArgs = nullptr;
  if (_currentArgCount > WEBSERVER_MAX_POST_ARGS) { _currentArgCount = 0; return; }""")
    text = replace(text, "new RequestArgument[_currentArgCount + 1];", """new (std::nothrow) RequestArgument[_currentArgCount + 1];
  if (!_currentArgs) { _currentArgCount = 0; return; }""")
    text = replace(text, "    _parseArguments(searchStr);", """    _parseArguments(searchStr);
    if (!_currentArgs) { HttpInput::refuse(client, 400); return CLIENT_MUST_STOP; }""", 2)
    text = replace(text, """      RequestArgument& arg = _currentArgs[arg_total];
      handler(arg.key, arg.value, data, equal_index, pos, key_end_pos, next_index);

      ++arg_total;
      pos = next_index + 1;
    }""", """      if (arg_total >= WEBSERVER_MAX_POST_ARGS) return arg_total + 1;
      if (handler) {
        RequestArgument& arg = _currentArgs[arg_total];
        handler(arg.key, arg.value, data, equal_index, pos, key_end_pos, next_index);
      }
      ++arg_total;
    }
    pos = next_index + 1;""")
    # A file can arrive whole and the form still fail after it. Tell the
    # upload handler, but never about an earlier request's upload.
    text = replace(text, "      // here: content is not yet read (plainBuf is still empty)\n",
                   "      // here: content is not yet read (plainBuf is still empty)\n      _currentUpload.reset();\n")
    text = replace(text, "if (!_parseForm(client, boundaryStr, contentLength)) {", """if (!contentLength || !boundaryStr.length() || boundaryStr.length() > 70 ||
          !_parseForm(client, boundaryStr, contentLength)) {
        delete[] _postArgs;
        _postArgs = nullptr;
        _postArgsLen = 0;
        if (_currentUpload && _currentUpload->status == UPLOAD_FILE_END) _parseFormUploadAborted();
        HttpInput::refuse(client, 400);""")
    # Read the entire multipart grammar, not just the outer loop, through
    # the length/deadline cursor. A failed file read still sends ABORTED.
    start = text.index("  (void) len;")
    end = text.index("  //start reading the form", start)
    text = text[:start] + """  HttpInput::Form<ClientType> form{client, len};
  String line;
  if (!form.readLine(line)) return false;
""" + text[end:]
    for indent in (6, 10, 14, 12):
        prefix = " " * indent
        old = ("" if indent == 12 else "line = ") + r"client.readStringUntil('\r');"
        text = replace(text, "\n" + prefix + old + "\n" + prefix + r"client.readStringUntil('\n');",
                       "\n" + prefix + "if (!form.readLine(line)) return false;")
    text = replace(text, r"""            line = client.readStringUntil('\r');
            client.readStringUntil('\n');""", "            if (!form.readLine(line)) return false;")
    text = replace(text, """if (!form.readLine(line)) return false;
              if (line.startsWith("--"+boundary)) break;""", """if (!form.readLine(line, true)) return false;
              if (line.startsWith("--"+boundary)) break;""")
    text = replace(text, "char fastBoundary[ fastBoundaryLen ];", "char fastBoundary[4 + 70 + 1];")
    text = replace(text, "int ret = _uploadReadByte(client);", "int ret = form.next();")
    text = replace(text, "_postArgs = new RequestArgument[WEBSERVER_MAX_POST_ARGS];", """_postArgs = new (std::nothrow) RequestArgument[WEBSERVER_MAX_POST_ARGS];
    if (!_postArgs) return false;
    int parts = _currentArgCount;
    size_t fieldBytes = 0;""")
    text = replace(text, "      String argName;", """      if (++parts > WEBSERVER_MAX_POST_ARGS) return false;
      String argName;""")
    text = replace(text, "              argValue += line;", """              fieldBytes += line.length() + 1;
              if (fieldBytes > 4096) return false;
              argValue += line;""")
    text = replace(text, "_currentUpload.reset(new HTTPUpload());", """auto next = new (std::nothrow) HTTPUpload();
            if (!next) return false; // keep the last file's state for the abort
            _currentUpload.reset(next);""")
    # Reuse the bounded array rather than allocating and copying a third one.
    start = text.index("    _currentArgs = new RequestArgument[_postArgsLen];")
    end = text.index("    return true;", start)
    return text[:start] + """    _currentArgs = _postArgs;
    _currentArgCount = _postArgsLen;
    _postArgs = nullptr;
    _postArgsLen = 0;
""" + text[end:]


def function(text, name):
    """One function of a template or class, from the line before its name to the closing brace."""
    if text.count(name) != 1:
        raise RuntimeError("unrecognized core: " + name)
    i = text.index(name)
    return text[text.rindex("\n", 0, text.rindex("\n", 0, i)) + 1:text.index("\n}\n", i) + 3]


def generate(env):
    native = env.get("PIOPLATFORM") == "native"
    if native and os.environ.get("IOTA_CORE_TEST") != "1":
        return
    home = Path(os.environ.get("PLATFORMIO_CORE_DIR", Path.home() / ".platformio"))
    sdk = home / "packages/framework-arduinoespressif8266" if native else Path(
        env.PioPlatform().get_package_dir("framework-arduinoespressif8266"))
    src = sdk / "libraries/ESP8266WebServer/src"
    out = Path(env.subst("$BUILD_DIR")) / "http"
    out.mkdir(parents=True, exist_ok=True)

    def pinned(name, digest, src=src):
        data = (src / name).read_bytes()
        if hashlib.sha256(data).hexdigest() != digest:
            raise RuntimeError("HTTP patch requires core 3.1.2 " + name)
        return data.decode()

    def emit(name, text):
        dest = out / name
        if not dest.exists() or dest.read_text() != text:
            dest.write_text(text)

    header = pinned("ESP8266WebServer.h", "167b098fa4f964fc92ae9b89d531a69e3984561d4ca0729ab857f8f36d52dd67")
    stock = pinned("ESP8266WebServer-impl.h", "19934c7352eea30acb6d30ab6314d1b794fa5311d88fd3cdc7edaa6cdb7bb150")
    impl = service(stock)
    # Not patched. service() relies on write() sending nothing once status() is CLOSED.
    context = pinned("ClientContext.h", "35eff27c222b681fa75f7084caef5dfb3fa9cd89be887e1bffa40931e45c8af5",
                     sdk / "libraries/ESP8266WiFi/src/include")
    parser = parse(pinned("Parsing-impl.h", "f8fe756b04222f20c49813ea63f0c8a90a99034255324de84349e32755afe818"))
    if native:
        i = impl.index("::handleClient()")
        emit("core_handle.inc", impl[impl.rindex("template", 0, i):impl.index("template", i)])
        emit("core_parse.inc", parser[parser.index("#ifndef WEBSERVER_MAX_POST_ARGS"):])
        # test_peer_closed runs both versions of these over the core's own write path.
        sends = ("::send(int code, const char* content_type, Stream* stream", "::sendContent(Stream* content")
        for name, text in (("core_send_stock.inc", stock), ("core_send.inc", impl)):
            emit(name, "\n".join(function(text, f) for f in sends))
        emit("core_context.inc", "\n".join(l for l in context.splitlines() if not l.startswith("#include")))
        emit("core_stream.inc", function(pinned(
            "StreamSend.cpp", "fae1fdcfffbff6deb32741ebce574c579c0518b94afdd89082368ae5a776aba6",
            sdk / "cores/esp8266"), "Stream::SendGenericPeekBuffer("))
    else:
        emit("IotaWebCore.h", header)
        emit("ESP8266WebServer-impl.h", impl)
        emit("Parsing-impl.h", parser)
        env.Append(CPPPATH=[str(src)])
    env.Append(CPPPATH=[str(out)])


generate(env)
