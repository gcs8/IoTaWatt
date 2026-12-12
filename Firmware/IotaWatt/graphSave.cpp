#ifdef IOTAWATT_HOST_TEST
#include "host_web_deps.h"              // host unit tests (Firmware/test/shim)
#else
#include "IotaWatt.h"
#endif

#include <new>
#include "settings.h"
#define graphDir "graphs"
#define GRAPH_FILE_MAX 8192            // S32: bigger than any graph the pages save
#define GRAPH_CHUNK    1024
String hashName(const char* name);

void handleGraphCreate(){
  File graphFile = SD.open(graphDir);
  if(graphFile ? !graphFile.isDirectory() : !SD.mkdir(graphDir))
    return server.send(500, txtPlain_P, F("Graph directory unavailable."));
  graphFile.close();
  
  trace(T_uploadGraph,11);
  if(server.arg("data").length() > GRAPH_FILE_MAX){       // S32: the lists skip bigger files
    server.send(413, txtPlain_P, F("Graph too large."));
    return;
  }
  JsonDocument Json;
  DeserializationError jsonError = deserializeJson(Json, server.arg("data"));
  JsonObject graph = Json.as<JsonObject>();
  if(jsonError || ! graph["name"].is<const char*>()){
    server.send(400, txtPlain_P, F("Invalid graph data."));
    return;
  }
  String filePath = graphDir;
  String fileName = hashName(graph["name"].as<const char*>());
  filePath += "/" + fileName + ".txt";
  Json.clear();
  const String& data = server.arg("data");
  if(!Settings::stage(filePath, (const uint8_t*)data.c_str(), data.length()))
    return server.send(500, txtPlain_P, F("Couldn't write graph."));
  graphFile = SD.open(filePath + F(".tmp"));
  String stored = graphFile ? graphFile.readString() : String();
  graphFile.close();
  if(stored != data || deserializeJson(Json, stored) || !Settings::publish(filePath))
    return server.send(500, txtPlain_P, F("Couldn't save graph."));
  String response(F("{\"success\":true,\"message\":\"graph saved id:"));
  response += fileName + "\"}";
  server.send(200, appJson_P, response);  
  return;
}

        // S31: a graph id is its file name in /graphs, as the lists send it: the name hashName() gives
        // (base64 letters) and ".txt". Anything else, "../" above all, is refused.

static bool graphIdValid(const String& id){
  int dot = id.length() - 4;
  if(dot < 1 || dot > 16 || ! id.substring(dot).equalsIgnoreCase(F(".txt"))) return false;
  for(int i = 0; i < dot; i++){
    char c = id[i];
    if( ! isalnum((unsigned char)c) && c != '+' && c != '-' && c != '_' && c != '=') return false;
  }
  return true;
}

void handleGraphDelete(){
  String filePath = graphDir;
  String fileName = server.arg("id");
  if( ! graphIdValid(fileName)){
    server.send(400, txtPlain_P, F("Invalid graph id."));
    return;
  }
  filePath += "/" + fileName;
  if(!Settings::erase(filePath)) return server.send(500, txtPlain_P, F("Delete failed."));
  server.send(200, txtJson_P, F("{\"success\":true,\"message\":\"deleted\"}"));
}

        // Send a JSON array built from the files in the graph directory: list() is called with each
        // file's contents (null-terminated) and appends its entry, if any, to response.

        // S32: the list is streamed in chunks (each entry is appended to response, which is sent when it
        // passes GRAPH_CHUNK), not built whole: a dozen graphs, or one big file, ran the heap out. A file
        // bigger than any graph the pages save is skipped, and so is one whose buffer can't be had.


static void sendGraphList(std::function<bool(File& file, char* contents, uint32_t size, String& response)> list){
  File directory = SD.open(graphDir);
  server.setContentLength(CONTENT_LENGTH_UNKNOWN);
  server.send(200, appJson_P, "");
  String response = "[";
  bool first = true;
  if(directory && directory.isDirectory()){
    File graphFile;
    while((graphFile = directory.openNextFile())){
      yield();                            // skipped files send nothing: keep the watchdog fed
      String name = graphFile.name();
      if(name.endsWith(F(".prev"))){
        graphFile.close();
        name.remove(name.length()-5);
        String path = String(F("graphs/")) + name;
        if(!graphIdValid(name) || SD.exists(path)) continue;
        Settings::recover(path);
        graphFile = SD.open(path);
        if(!graphFile) continue;
      }
      if(name.endsWith(F(".tmp"))){ graphFile.close(); continue; }
      uint32_t fileSize = graphFile.size();
      char* bufr = fileSize <= GRAPH_FILE_MAX ? new (std::nothrow) char[fileSize + 1] : nullptr;
      if(bufr){
        int got = graphFile.read((uint8_t*)bufr, fileSize);
        fileSize = got > 0 ? got : 0;     // -1 on a card read error
        bufr[fileSize] = 0;
        unsigned int before = response.length();
        if( ! first) response += ',';
        if(list(graphFile, bufr, fileSize, response)) first = false;
        else response.remove(before);     // nothing listed: drop the comma
        delete[] bufr;
      }
      graphFile.close();
      if(response.length() >= GRAPH_CHUNK){
        server.sendContent(response);
        response = "";
      }
    }
  }
  if(directory) directory.close();
  response += ']';
  server.sendContent(response);
  server.sendContent("");
}

static void addGraphId(String& response, File& file){
  response += ",\"id\":\"";
  response += file.name();
  response += "\"}";
}

        // The original Graph page's graphs: those with "start", sent whole.

void handleGraphGetall(){
  sendGraphList([](File& file, char* contents, uint32_t size, String& response){
    if(size < 10) return false;                 // too short to hold "start"
    contents[size - 1] = 0;                     // drop the closing brace, addGraphId puts it back
    if( ! strstr(contents, "\"start\"")) return false;
    server.sendContent(response);               // the graph itself straight from its buffer: no second copy
    response = "";
    server.sendContent(contents, strlen(contents));
    addGraphId(response, file);
    return true;
  });
}

        // Graph+'s graphs: those without "start", sent as name and id.

void handleGraphGetallplus(){
  sendGraphList([](File& file, char* contents, uint32_t size, String& response){
    JsonDocument filter;                        // only what the list needs: a small document
    filter["name"] = true;
    filter["start"] = true;
    JsonDocument Json;
    DeserializationError jsonError = deserializeJson(Json, contents, DeserializationOption::Filter(filter));
    JsonObject graph = Json.as<JsonObject>();
    if(jsonError || graph.isNull() || ! graph[F("start")].isNull()) return false;
    if( ! graph[F("name")].is<const char*>()) return false;
    response += "{\"name\":";
    String name;
    serializeJson(graph[F("name")], name);                // S32: escaped (a '"' in a name broke the list)
    response += name;
    addGraphId(response, file);
    return true;
  });
}

