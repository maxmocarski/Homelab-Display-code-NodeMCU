#include <FS.h>
#include <SPI.h>
#include <TFT_eSPI.h>
#include <ESP8266WiFi.h>
#include <ESP8266HTTPClient.h>
#include <WiFiManager.h>
#include <ArduinoJson.h>

static const char PROM_URL[] = "http://192.168.1.24:9099/api/v1/query";
static const unsigned long REFRESH_MS = 60000;
static const unsigned long RETRY_MS = 10000;
static uint16_t calibration[] = {394, 3564, 236, 3602, 7};

// Full-match chip regex; the display uses the hottest matching CPU sensor.
struct Host { const char *name, *shortName, *instance, *chipPattern, *sensor; };
static const Host hosts[] = {
  {"Guzdek Server", "Guzdek",  "192.168.1.24:9100", "pci0000:00_0000:00:18_3", "temp1"},
  {"Guzdek AI",     "AI",      "192.168.1.34:9100", "pci0000:00_0000:00:18_3", "temp1"},
  {"Gudzek Storage","Storage", "192.168.1.16:9100", "platform_coretemp_[01]",  "temp1"}
};
static const unsigned HOSTS = sizeof(hosts) / sizeof(hosts[0]);


#include <math.h>
#include <stdlib.h>
#include <string.h>


enum Field { F_UP, F_TEMP, FIELD_CPU_LOAD, F_RAM, F_FIELDS };
static const char *const keys[] = {"up", "temp", "cpu", "ram"};
struct Snapshot {
  float values[HOSTS][F_FIELDS];
  void clear() {
    for (auto &row : values) for (float &v : row) v = NAN;
  }
  void accept(const char *host, const char *key, const char *raw) {
    if (!host || !key || !raw) return;
    char *end;
    float value = strtof(raw, &end);
    if (end == raw || *end || !isfinite(value)) return;
    for (unsigned h = 0; h < HOSTS; ++h)
      for (unsigned f = 0; f < F_FIELDS; ++f)
        if (!strcmp(host, hosts[h].instance) && !strcmp(key, keys[f]))
          values[h][f] = value;
  }
};

inline String tagged(const String &expr, const char *key) {
  return String("label_replace((") + expr + "),\"field\",\"" + key + "\",\"\",\".*\")";
}

// Scope each selector to one configured instance. Aggregate before adding
// the field label so the response has at most four short rows per host.
inline String buildQuery() {
  String query;
  query.reserve(4200);
  for (const Host &h : hosts) {
    String instance = String("job=\"node\",instance=\"") + h.instance + "\"";
    String sel = String("{") + instance + "}";
    String temp = String("node_hwmon_temp_celsius{") + instance + ",sensor=\"" + h.sensor + "\"";
    temp += String(",chip=~\"") + h.chipPattern + "\"";
    temp += "}";
    if (query.length()) query += " or ";
    query += tagged(String("max by(instance)(up") + sel + ")", "up");
    query += " or ";
    query += tagged(String("max by(instance)(") + temp + ")", "temp");
    query += " or ";
    query += tagged(String("100*(1-avg by(instance)(rate(node_cpu_seconds_total{") + instance + ",mode=\"idle\"}[2m])))", "cpu");
    query += " or ";
    query += tagged(String("100*(1-max by(instance)(node_memory_MemAvailable_bytes") + sel +
                    ")/max by(instance)(node_memory_MemTotal_bytes" + sel + "))", "ram");
  }
  return query;
}


#ifndef TOUCH_CS
#error "Select your wired TFT_eSPI setup, including TOUCH_CS, before compiling."
#endif

TFT_eSPI tft;
WiFiManager wifi;
Snapshot displayed;
String queryBody;
String statusText = "Waiting for Wi-Fi";
int page = 0;
bool pressed = false, hadWifi = false, sampled = false, fresh = false;
const unsigned long ROTATION_MS = 15000;
const unsigned PAGE_COUNT = HOSTS + 2;
bool paused = false;
unsigned long pageSince, releasedAt, graphTick;
bool touchSeen = false, graphStarted = false;
int8_t history[HOSTS][30];
unsigned graphPos = 0;
const char AI_URL[] = "http://192.168.1.34:9835/summary";
String model, webState, gpuText, vramText, tokenText, coverage;
bool aiFresh = false;
unsigned long lastAttempt, lastGood, nextDelay = 0, footerTick;

String formEncode(const String &input) {
  static const char hex[] = "0123456789ABCDEF";
  String out = "query=";
  out.reserve(input.length() * 2 + 16);
  for (unsigned i = 0; i < input.length(); ++i) {
    unsigned char c = input[i];
    if (isalnum(c) || c == '-' || c == '_' || c == '.' || c == '~') out += char(c);
    else { out += '%'; out += hex[c >> 4]; out += hex[c & 15]; }
  }
  return out;
}

bool fetchSnapshot() {
  WiFiClient client;
  HTTPClient http;
  http.useHTTP10(true); // Stream an unchunked response straight into ArduinoJson.
  http.setTimeout(1800);
  if (!http.begin(client, PROM_URL)) { statusText = "Invalid Prometheus URL"; return false; }
  http.addHeader("Content-Type", "application/x-www-form-urlencoded");
  int code = http.POST(queryBody);
  bool ok = false;
  if (code == 200) {
    DynamicJsonDocument doc(6144);
    DeserializationError err = deserializeJson(doc, http.getStream());
    JsonArray rows = doc["data"]["result"].as<JsonArray>();
    ok = !err && !rows.isNull() && doc["status"] == "success" && doc["data"]["resultType"] == "vector";
    if (ok) {
      displayed.clear();
      for (JsonObject r : rows)
        displayed.accept(r["metric"]["instance"], r["metric"]["field"], r["value"][1]);
      statusText = rows.size() ? "Updated" : "No matching instances";
      Serial.printf("Prometheus returned %u rows\n", unsigned(rows.size()));
    } else {
      statusText = "Invalid Prometheus reply";
      Serial.printf("JSON: %s\n", err.c_str());
    }
  } else {
    statusText = String("Prometheus HTTP ") + code;
    if (code < 0) Serial.println(http.errorToString(code));
    else Serial.println(http.getString().substring(0, 240));
  }
  http.end();
  return ok;
}

void label(const String &s, int x, int y, uint16_t color, int font) {
  tft.setTextColor(color, TFT_BLACK);
  tft.drawString(s, x, y, font);
}

String reading(unsigned h, unsigned f) {
  float v = displayed.values[h][f];
  if (!sampled || displayed.values[h][F_UP] == 0 || !isfinite(v)) return "--";
  return String(v, f == F_TEMP ? 1 : 0) + (f == F_TEMP ? " C" : "%");
}

void getAi() {
  aiFresh = false;
  WiFiClient client;
  HTTPClient http;
  http.useHTTP10(true);
  http.setTimeout(1600);
  if (!http.begin(client, AI_URL)) return;
  if (http.GET() == 200) {
    DynamicJsonDocument doc(2048);
    if (!deserializeJson(doc, http.getStream()) && doc["v"] == 1 && doc["age"].as<long>() <= 150) {
      model = doc["model"] | "Unavailable";
      webState = doc["web"] | "Unknown";
      gpuText = doc["gpu"].isNull() ? "--" : String(doc["gpu"].as<int>()) + "%";
      vramText = "--";
      if (!doc["used"].isNull() && !doc["total"].isNull())
        vramText = String(doc["used"].as<float>() / 1024, 1) + " / " +
                   String(doc["total"].as<float>() / 1024, 1) + " GiB";
      tokenText = doc["tokens"] | "--";
      coverage = doc["coverage"] | "Usage unavailable";
      aiFresh = true;
    }
  }
  http.end();
}

void rememberCpu() {
  unsigned long now = millis();
  unsigned long steps = graphStarted ? (now - graphTick) / REFRESH_MS : 1;
  if (!steps) return;
  graphTick = graphStarted ? graphTick + steps * REFRESH_MS : now;
  graphStarted = true;
  if (steps > 30) steps = 30;
  while (steps--) {
    graphPos = (graphPos + 1) % 30;
    for (unsigned h=0; h<HOSTS; ++h) history[h][graphPos] = -1;
  }
  for (unsigned h=0; h<HOSTS; ++h) {
    float cpu = displayed.values[h][FIELD_CPU_LOAD];
    if (hadWifi && fresh && displayed.values[h][F_UP] == 1 && isfinite(cpu))
      history[h][graphPos] = roundf(constrain(cpu, 0.0f, 100.0f));
  }
}

String hostState(unsigned h) {
  if (!hadWifi || !fresh || !sampled) return "UNKNOWN";
  float up = displayed.values[h][F_UP];
  return up == 1 ? "ONLINE" : up == 0 ? "UNREACHABLE" : "UNKNOWN";
}

uint16_t stateColor(const String &state) {
  return state == "ONLINE" ? TFT_GREEN : state == "UNREACHABLE" ? TFT_ORANGE : TFT_LIGHTGREY;
}

void nav() {
  tft.drawFastHLine(0, 204, 320, TFT_DARKGREY);
  label("< Prev", 12, 212, TFT_LIGHTGREY, 2);
  label(paused ? "> Resume" : "|| Pause", 125, 212, TFT_WHITE, 2);
  label("Next >", 259, 212, TFT_LIGHTGREY, 2);
}

void graph(unsigned h) {
  label("CPU history   /   30 min", 12, 102, TFT_LIGHTGREY, 2);
  tft.drawRect(12, 125, 295, 48, TFT_DARKGREY);
  int previous = -1;
  for (unsigned i=0; i<30; ++i) {
    int v = history[h][(graphPos + 1 + i) % 30];
    if (v < 0) { previous = -1; continue; }
    int x = 15 + i*10, y = 169 - (v*41)/100;
    if (previous >= 0) tft.drawLine(x-10, previous, x, y, TFT_CYAN);
    else tft.drawPixel(x,y,TFT_CYAN);
    previous = y;
  }
}

void drawPage() {
  tft.fillScreen(TFT_BLACK);
  bool aiPage = page == int(PAGE_COUNT-1);
  label(page == 0 ? "Server status" : aiPage ? "Ollama / Open WebUI" : hosts[page-1].name,
        10, 5, TFT_WHITE, 4);
  tft.drawFastHLine(10, 35, 300, TFT_CYAN);
  if (page == 0) {
    for (unsigned h=0; h<HOSTS; ++h) {
      int y = 48 + 45*h;
      String state = hostState(h);
      tft.fillCircle(16,y+12,5,stateColor(state));
      label(hosts[h].shortName,30,y,TFT_WHITE,4);
      label(state,155,y+4,stateColor(state),2);
      if (state == "ONLINE") label(reading(h,F_TEMP),245,y+4,TFT_CYAN,2);
    }
  } else if (aiPage) {
    label("Ollama loaded",10,42,TFT_LIGHTGREY,2);
    label(aiFresh ? model.substring(0,28) : "--",125,42,TFT_CYAN,2);
    label("Open WebUI",10,67,TFT_LIGHTGREY,2);
    label(aiFresh ? webState : "--",125,67,TFT_WHITE,2);
    label("GPU / VRAM",10,92,TFT_LIGHTGREY,2);
    label(aiFresh ? gpuText + "   " + vramText : "--",125,92,TFT_CYAN,2);
    label("My recorded tokens",10,122,TFT_LIGHTGREY,2);
    label(aiFresh ? tokenText : "--",10,143,TFT_WHITE,4);
    label(aiFresh ? coverage : "AI collector unavailable",10,180,TFT_LIGHTGREY,2);
  } else {
    unsigned h=page-1;
    String state = hostState(h);
    label(state,12,40,stateColor(state),2);
    const char *names[]={"Temp","CPU","RAM"};
    for (unsigned i=0; i<3; ++i) {
      int x=12+i*103;
      label(names[i],x,59,TFT_LIGHTGREY,2);
      label(state=="ONLINE" ? reading(h,i+1) : "--",x,77,TFT_CYAN,2);
    }
    graph(h);
  }
  if (!aiPage) {
    String note = statusText;
    if (sampled) note += String("  ") + ((millis()-lastGood)/1000) + "s ago";
    label(note,10,180,fresh ? TFT_LIGHTGREY : TFT_YELLOW,2);
  }
  nav();
}

void setup() {
  Serial.begin(115200);
  displayed.clear();
  memset(history,-1,sizeof(history));
  tft.init();
  tft.setRotation(1);
  tft.setTouch(calibration);
  tft.fillScreen(TFT_BLACK);
  label("Connecting to Wi-Fi",10,48,TFT_WHITE,4);
  label("Setup: Server-Monitor-AP",10,98,TFT_CYAN,2);
  label("Open 192.168.4.1",10,121,TFT_WHITE,2);
  WiFi.mode(WIFI_STA);
  WiFi.setAutoReconnect(true);
  wifi.setConfigPortalBlocking(false);
  wifi.setConnectTimeout(12);
  wifi.autoConnect("Server-Monitor-AP");
  queryBody = formEncode(buildQuery());
  pageSince = millis();
}

void loop() {
  wifi.process();
  bool connected = WiFi.status() == WL_CONNECTED;
  if (connected != hadWifi) {
    hadWifi = connected;
    fresh = aiFresh = false;
    nextDelay = 0;
    statusText = connected ? "Fetching" : "Wi-Fi disconnected";
    drawPage();
  }
  uint16_t x,y;
  bool down = tft.getTouch(&x,&y);
  if (down && !pressed && (!touchSeen || millis()-releasedAt >= 90)) {
    touchSeen = true;
    if (x < tft.width()/4) page = (page+PAGE_COUNT-1)%PAGE_COUNT;
    else if (x >= 3*tft.width()/4) page = (page+1)%PAGE_COUNT;
    else if (y >= 204) paused = !paused;
    pageSince = millis();
    drawPage();
  }
  if (!down && pressed) releasedAt = millis();
  pressed = down;
  if (connected && !pressed && millis()-lastAttempt >= nextDelay) {
    fresh = fetchSnapshot();
    lastAttempt = millis();
    nextDelay = fresh ? REFRESH_MS : RETRY_MS;
    if (fresh) { sampled = true; lastGood = lastAttempt; }
    getAi();
    rememberCpu();
    drawPage();
  } else if (!connected && graphStarted && millis()-graphTick >= REFRESH_MS) {
    rememberCpu();
  }
  if (connected && !paused && !pressed && millis()-pageSince >= ROTATION_MS) {
    page = (page+1)%PAGE_COUNT;
    pageSince = millis();
    drawPage();
  }
  if (connected && page < int(PAGE_COUNT-1) && millis()-footerTick >= 1000) {
    footerTick = millis();
    tft.fillRect(8,179,306,19,TFT_BLACK);
    String note = statusText;
    if (sampled) note += String("  ") + ((millis()-lastGood)/1000) + "s ago";
    label(note,10,180,fresh ? TFT_LIGHTGREY : TFT_YELLOW,2);
  }
  yield();
}
