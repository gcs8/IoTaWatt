// /query (CSVquery): argument parsing, grouping, units, formats, limits and the time budget, run on a
// real IotaLog filled with synthetic data whose every grouped value is known.
#include <unity.h>
#include "host_query_deps.h"
#include "host_xbuf.h"
#include "IotaLog.cpp"
#include "IotaScript.cpp"
#include "timeRules.cpp"
#include "CSVquery.cpp"

static uint32_t T0;                                        // 2026-11-23 00:00 UTC
static const int DAYS = 2;
static IotaInputChannel* chans[2];
static double wattsAt(uint32_t t){ return 100.0 * (1 + ((t - T0) / 3600) % 24); }   // changes every hour

static void buildLog(){
  SD.reset();
  Current_log.~IotaLog(); new (&Current_log) IotaLog(256, 5, 365, 24);
  Current_log.begin("/iotawatt/iotalog.log");
  IotaLogRecord r; double wh = 0, vh = 0, hzh = 0, hours = 0;
  for(uint32_t t = T0; t <= T0 + DAYS * 86400; t += 5){
    if(t > T0){ double dh = 5.0 / 3600; hours += dh; wh += wattsAt(t - 5) * dh; vh += 120.0 * dh; hzh += 60.0 * dh; }
    r.UNIXtime = t; r.logHours = hours;
    r.accum1[0] = vh; r.accum2[0] = hzh;                    // VT: volt-hours, Hz-hours
    r.accum1[1] = wh; r.accum2[1] = wh / 0.8;               // CT: Wh, VAh (PF 0.8)
    Current_log.write(&r);
  }
}

void setUp(void){
  server.args.clear(); hostLog.clear(); hostMillis = 1000;
  localTimeDiff = 0; hostLocalOffset = 0; timezoneRule = nullptr;
  hostUTC = T0 + DAYS * 86400; hostLocalTime = hostUTC;
}
void tearDown(void){}

static std::string run(CSVquery& q){
  std::string out; uint8_t buf[1440]; size_t n; int guard = 0;
  // Each buffer takes time on the device: advance millis() so the 10 s budget (B27) behaves as there.
  while((n = q.readResult(buf, sizeof buf)) && guard++ < 20000){ out.append((char*)buf, n); hostMillis += 10; }
  if(guard >= 20000){
    std::string a; for(auto& kv : server.args) a += kv.first + "=" + kv.second + " ";
    printf("did not terminate: %s\n  output starts: %.120s\n", a.c_str(), out.c_str());
  }
  TEST_ASSERT_TRUE_MESSAGE(guard < 20000, "readResult did not terminate");
  return out;
}
static std::string query(std::initializer_list<std::pair<const char*, std::string>> a, bool expectOk = true){
  server.args.clear(); for(auto& kv : a) server.args[kv.first] = kv.second;
  CSVquery q;
  bool ok = q.setup();
  TEST_ASSERT_EQUAL_MESSAGE(expectOk, ok, q.failReason().c_str());
  return ok ? run(q) : std::string("FAIL:") + q.failReason().c_str();
}
static std::string U(uint32_t t){ return std::to_string(t); }

static void test_hourly_json_with_header(void){
  std::string out = query({{"select", "[time.utc.unix,Main.watts,Volts.volts]"}, {"begin", U(T0)}, {"end", U(T0 + 86400)},
                           {"group", "1h"}, {"format", "json"}, {"header", "yes"}});
  JsonDocument d; TEST_ASSERT_FALSE_MESSAGE(deserializeJson(d, out), out.c_str());
  TEST_ASSERT_EQUAL_UINT32(T0, d["range"][0].as<uint32_t>());
  TEST_ASSERT_EQUAL_UINT32(T0 + 86400, d["range"][1].as<uint32_t>());
  TEST_ASSERT_EQUAL_STRING("Main", d["labels"][1].as<const char*>());
  JsonArray data = d["data"];
  TEST_ASSERT_EQUAL_INT(24, data.size());
  for(int h = 0; h < 24; h++){
    TEST_ASSERT_EQUAL_UINT32(T0 + 3600 * h, data[h][0].as<uint32_t>());
    TEST_ASSERT_DOUBLE_WITHIN(0.05, 100.0 * (h + 1), data[h][1].as<double>());
    TEST_ASSERT_DOUBLE_WITHIN(0.05, 120.0, data[h][2].as<double>());
  }
}

static void test_total_coverage(void){
  auto total = [](const char* columns, uint32_t end, const char* coverage){
    return query({{"select", columns}, {"begin", U(T0 - 600)}, {"end", U(end)},
                  {"group", "all"}, {"header", "yes"}, {"coverage", coverage}});
  };
  auto original = total("[Main.wh]", T0 + 3600, "no");
  TEST_ASSERT_TRUE(original.find("measuredSeconds") == std::string::npos);
  auto covered = total("[Main.wh]", T0 + 3600, "yes");
  TEST_ASSERT_EQUAL_STRING((original.substr(0, original.size()-1) + ",\"measuredSeconds\":3600}").c_str(), covered.c_str());
  TEST_ASSERT_TRUE(total("[Main.wh]", T0, "yes").find("\"measuredSeconds\":0}") != std::string::npos);
  TEST_ASSERT_TRUE(total("[time]", T0, "yes").find("\"measuredSeconds\":null}") != std::string::npos);
}

static void test_units_and_decimals(void){
  std::string out = query({{"select", "[Main.wh,Main.va,Main.pf,Main.amps.d3,Volts.hz,Total]"}, {"begin", U(T0 + 7200)},
                           {"end", U(T0 + 10800)}, {"group", "1h"}, {"format", "json"}});
  JsonDocument d; TEST_ASSERT_FALSE_MESSAGE(deserializeJson(d, out), out.c_str());
  JsonArray row = d[0];
  TEST_ASSERT_DOUBLE_WITHIN(0.5, 300.0, row[0].as<double>());            // Wh in the hour 02:00-03:00
  TEST_ASSERT_DOUBLE_WITHIN(0.05, 375.0, row[1].as<double>());           // VA = W / 0.8
  TEST_ASSERT_DOUBLE_WITHIN(0.05, 0.8, row[2].as<double>());
  TEST_ASSERT_DOUBLE_WITHIN(0.0005, 375.0 / 120.0, row[3].as<double>()); // .d3: three decimals
  TEST_ASSERT_DOUBLE_WITHIN(0.005, 60.0, row[4].as<double>());
  TEST_ASSERT_DOUBLE_WITHIN(0.05, 300.0, row[5].as<double>());           // output script @1
}

static void test_csv_daily_and_raw(void){
  std::string csv = query({{"select", "[time.utc.iso,Main.watts]"}, {"begin", U(T0)}, {"end", U(T0 + 2 * 86400)},
                           {"group", "1d"}, {"format", "csv"}, {"header", "yes"}});
  TEST_ASSERT_EQUAL_STRING("Time, Main\r\n2026-11-23T00:00:00, 1250\r\n2026-11-24T00:00:00, 1250", csv.c_str());
  std::string raw = query({{"select", "[time.utc.unix,Main.watts]"}, {"begin", U(T0 + 3600)}, {"end", U(T0 + 3660)},
                           {"group", "5s"}, {"format", "json"}});
  JsonDocument d; TEST_ASSERT_FALSE(deserializeJson(d, raw));
  TEST_ASSERT_EQUAL_INT(12, d.size());
  TEST_ASSERT_DOUBLE_WITHIN(0.05, 200.0, d[0][1].as<double>());
}

static void test_group_auto(void){
  std::string out = query({{"select", "[time.utc.unix]"}, {"begin", U(T0)}, {"end", U(T0 + 2 * 86400)}, {"group", "auto"}, {"format", "json"}});
  JsonDocument d; TEST_ASSERT_FALSE(deserializeJson(d, out));
  TEST_ASSERT_EQUAL_INT(288, d.size());                                   // 172800 s / 400 -> 600 s groups
  TEST_ASSERT_EQUAL_UINT32(600, d[1][0].as<uint32_t>() - d[0][0].as<uint32_t>());
  // Even a window straddling the start of Current needs minute rows.
  out = query({{"select", "[time.utc.unix]"}, {"begin", U(T0 - 1800)}, {"end", U(T0 + 1800)}, {"group", "auto"}});
  TEST_ASSERT_FALSE(deserializeJson(d, out));
  TEST_ASSERT_EQUAL_INT(60, d.size());
}

// Runs last: a read-only card can have History alone. Current then has no first key.
static void test_group_auto_without_current(void){
  Current_log.end();
  std::string out = query({{"select", "[time.utc.unix]"}, {"begin", U(T0)}, {"end", U(T0 + 1800)}, {"group", "auto"}});
  JsonDocument d; TEST_ASSERT_FALSE(deserializeJson(d, out));
  TEST_ASSERT_EQUAL_INT(30, d.size());
}

static void test_dates_and_relative_times(void){
  struct { const char* begin; const char* end; uint32_t b, e; } c[] = {
    {"2026-11-23", "2026-11-24", T0, T0 + 86400},
    {"2026-11-23T01:00:00", "2026-11-23T03:00:00Z", T0 + 3600, T0 + 3 * 3600},
    {"d-1d", "d", T0 + 86400, T0 + 2 * 86400},                            // yesterday (now = T0 + 2 days)
    {"s-2h", "s", T0 + 2 * 86400 - 7200, T0 + 2 * 86400},
  };
  for(auto& x : c){
    std::string out = query({{"select", "[time.utc.unix]"}, {"begin", x.begin}, {"end", x.end}, {"group", "1h"},
                             {"format", "json"}, {"header", "yes"}});
    JsonDocument d; TEST_ASSERT_FALSE_MESSAGE(deserializeJson(d, out), x.begin);
    TEST_ASSERT_EQUAL_UINT32_MESSAGE(x.b, d["range"][0].as<uint32_t>(), x.begin);
    TEST_ASSERT_EQUAL_UINT32_MESSAGE(x.e, d["range"][1].as<uint32_t>(), x.end);
  }
}

static void test_unsigned_continuations(void){
  static_assert(sizeof(int) == 4 && sizeof(time_t) == 8, "match Xtensa printf and mktime widths");
  for(const char* fmt : {"csv", "json"}){
    server.args = {{"select", "[time.utc.unix]"}, {"begin", "2147483647"}, {"end", "2147483660999"},
                   {"group", "5s"}, {"format", fmt}, {"header", "yes"}, {"limit", "1"}};
    CSVquery first; TEST_ASSERT_TRUE(first.setup());
    auto out = run(first);
    std::string next;
    if(fmt[0] == 'c'){
      std::string prefix = "2147483650\r\nLimit exceeded at ";
      auto at = out.find(prefix); TEST_ASSERT_TRUE_MESSAGE(at != std::string::npos, out.c_str());
      next = out.substr(at + prefix.size());
    } else {
      JsonDocument d; TEST_ASSERT_FALSE(deserializeJson(d, out));
      TEST_ASSERT_TRUE(d["limit"].is<uint32_t>());
      next = U(d["limit"].as<uint32_t>());
    }
    TEST_ASSERT_EQUAL_STRING("2147483655", next.c_str());
    server.args["begin"] = next;
    CSVquery second; TEST_ASSERT_TRUE(second.setup());
    out = run(second);
    TEST_ASSERT_TRUE_MESSAGE(out.find(fmt[0] == 'c' ? "\r\n2147483655" : "[[2147483655]]") != std::string::npos, out.c_str());
    CSVquery slow; TEST_ASSERT_TRUE(slow.setup()); hostMillis += 10000;
    out = run(slow);
    TEST_ASSERT_TRUE_MESSAGE(out.find(fmt[0] == 'c' ? "Limit exceeded at 2147483655 (time limit)" : "\"limit\":2147483655,\"timeout\":true") != std::string::npos, out.c_str());
  }
}

static void test_calendar_across_2038(void){
  hostLocalTime = hostUTC = 2208988800u; // 2040-01-01
  struct { const char *begin, *end, *group, *rows; } cases[] = {
    {"2038-01-19T03:14:07Z", "2038-01-19T05:00:00", "1h", "[[2147483650],[2147486400]]"},
    {"2147483648", "2038-01-21", "1d", "[[2147483650],[2147558400]]"},
    {"M", "M+3M", "1M", "[[2208988800],[2211667200],[2214172800]]"},
    {"2100-02-28", "2100-03-02T00:00:00Z", "1d", "[[4107456000],[4107542400]]"},
    {"2104-02-29Z", "2104-03-01", "1d", "[[4233686400]]"},
    {"2106-02-07T06:28:10Z", "2106-02-07T06:28:15Z", "all", "[[4294967290]]"},
    {"4294857600", "4294967295", "1d", "[[4294857600],[4294944000]]"},
    {"0000000005", "4294967295", "all", "[[5]]"},
    {"2147483650", "2208988800", "1000000w", "[[2147483650]]"},
  };
  for(auto& x : cases){
    auto out = query({{"select", "[time.utc.unix]"}, {"begin", x.begin}, {"end", x.end}, {"group", x.group}});
    TEST_ASSERT_EQUAL_STRING_MESSAGE(x.rows, out.c_str(), x.group);
  }
}

static void test_reject_wrapped_ranges(void){
  hostLocalTime = hostUTC = 2208988800u;
  for(const char* bad : {"4294967301", "4294967301999", "9999999999", "4294969322", "-4294965270", "y-71y", "y+67y",
                         "2026-01-01T12:00:60", "2026-01-01T24:01", "2023-02-29",
                         "2100-02-29Z", "2100-02-29T00:00:00", "2106-02-07T06:28:16Z"}){
    query({{"select", "[time.utc.unix]"}, {"begin", bad}, {"end", "4294967295"}, {"group", "all"}}, false);
    query({{"select", "[time.utc.unix]"}, {"begin", "0000000005"}, {"end", bad}, {"group", "all"}}, false);
  }
  hostUTC = hostLocalTime = 5; hostLocalOffset = 3600;
  query({{"select", "[time.utc.unix]"}, {"begin", "s"}, {"end", "4294967295"}, {"group", "all"}}, false);
}

static void test_limit_marker(void){
  std::string out = query({{"select", "[time.utc.unix,Main.watts]"}, {"begin", U(T0)}, {"end", U(T0 + 86400)},
                           {"group", "1h"}, {"format", "json"}, {"header", "yes"}, {"limit", "10"}});
  JsonDocument d; TEST_ASSERT_FALSE_MESSAGE(deserializeJson(d, out), out.c_str());
  TEST_ASSERT_EQUAL_INT(10, d["data"].size());
  TEST_ASSERT_EQUAL_UINT32(T0 + 36000, d["limit"].as<uint32_t>());
}

// B27: a query that runs past the time budget ends with the "limit" marker (CSV, JSON with header),
// or aborts the transfer (headerless JSON, which has nowhere to put a marker).
static void test_time_budget(void){
  for(int mode = 0; mode < 3; mode++){
    server.args = {{"select", "[time.utc.unix,Main.watts]"}, {"begin", U(T0)}, {"end", U(T0 + 86400)}, {"group", "1h"},
                   {"limit", "none"}, {"format", mode == 0 ? "csv" : "json"}, {"header", mode == 2 ? "no" : "yes"}};
    CSVquery q; TEST_ASSERT_TRUE(q.setup());
    hostMillis += 10000;                                                   // at the 10 s budget
    std::string out = run(q);
    if(mode == 0) TEST_ASSERT_TRUE_MESSAGE(out.find("Limit exceeded at ") != std::string::npos && out.find(" (time limit)") != std::string::npos, out.c_str());   // the row-limit prefix clients match
    if(mode == 1){ JsonDocument d; TEST_ASSERT_FALSE(deserializeJson(d, out)); TEST_ASSERT_TRUE(d["timeout"].as<bool>()); }
    if(mode == 2){ TEST_ASSERT_TRUE(q.timedOut()); JsonDocument d; TEST_ASSERT_TRUE((bool)deserializeJson(d, out)); }   // incomplete
  }
}

static void test_missing_data_modes(void){
  for(const char* m : {"null", "zero", "skip"}){
    std::string out = query({{"select", "[time.utc.unix,Main.watts]"}, {"begin", U(T0 - 7200)}, {"end", U(T0 + 3600)},
                             {"group", "1h"}, {"format", "json"}, {"missing", m}});
    JsonDocument d; TEST_ASSERT_FALSE_MESSAGE(deserializeJson(d, out), out.c_str());
    if(!strcmp(m, "skip")) TEST_ASSERT_EQUAL_INT_MESSAGE(1, d.size(), m);
    else { TEST_ASSERT_EQUAL_INT_MESSAGE(3, d.size(), m);
           if(!strcmp(m, "null")) TEST_ASSERT_TRUE(d[0][1].isNull()); else TEST_ASSERT_EQUAL_INT(0, d[0][1].as<int>()); }
  }
}

static void test_show_series(void){
  server.args = {{"show", "series"}};
  CSVquery q; TEST_ASSERT_TRUE(q.setup());
  std::string out = run(q);
  JsonDocument d; TEST_ASSERT_FALSE_MESSAGE(deserializeJson(d, out), out.c_str());
  TEST_ASSERT_TRUE(out.find("\"Main\"") != std::string::npos);
  TEST_ASSERT_TRUE(out.find("\"Total\"") != std::string::npos);
}

static void test_invalid_requests(void){
  const std::string b = U(T0), e = U(T0 + 3600);
  query({{"select", "[time]"}, {"end", e}, {"group", "1h"}}, false);                                  // no begin
  query({{"select", "[time]"}, {"begin", e}, {"end", b}, {"group", "1h"}}, false);                    // end < begin
  query({{"select", "[time]"}, {"begin", b}, {"end", e}, {"group", "7"}}, false);                     // not a multiple of 5
  query({{"select", "[time]"}, {"begin", b}, {"end", e}, {"group", "1h"}, {"format", "xml"}}, false);
  query({{"select", "[time]"}, {"begin", b}, {"end", e}, {"group", "1h"}, {"limit", "0"}}, false);
  query({{"select", "time"}, {"begin", b}, {"end", e}, {"group", "1h"}}, false);                      // not an array
  query({{"select", "[nosuch]"}, {"begin", b}, {"end", e}, {"group", "1h"}}, false);
  query({{"select", "[Main.furlongs]"}, {"begin", b}, {"end", e}, {"group", "1h"}}, false);
  std::string r = query({{"select", "[]"}, {"begin", b}, {"end", e}, {"group", "1h"}}, false);       // B4
  TEST_ASSERT_TRUE(r.find("No series") != std::string::npos);
  query({{"select", "[,time]"}, {"begin", b}, {"end", e}, {"group", "1h"}, {"format", "json"}});      // B4: empty element dropped
  query({{"select", "[time]"}, {"begin", U(T0 - 7200)}, {"end", e}, {"group", "1h"}, {"missing", "skip"},
         {"format", "json"}});                                                                       // B16: terminates
  query({{"select", "[time]"}, {"begin", "2026-13-01"}, {"end", e}, {"group", "1h"}}, false);
  query({{"select", "[time]"}, {"begin", "d+0d"}, {"end", e}, {"group", "1h"}}, false);
}

// A zero-length group must not loop: "all" over an empty range, and groups that don't advance.
static void test_groups_always_advance(void){
  for(const char* g : {"all", "1h", "5s"}){
    server.args = {{"select", "[time.utc.unix,Main.watts]"}, {"begin", U(T0 + 3600)}, {"end", U(T0 + 3600)},
                   {"group", g}, {"format", "json"}, {"limit", "none"}};
    CSVquery q;
    if(!q.setup()) continue;
    uint32_t before = hostMillis;
    std::string out; uint8_t buf[1440]; size_t n; int calls = 0;
    while((n = q.readResult(buf, sizeof buf)) && calls++ < 1000) out.append((char*)buf, n);   // no millis: no budget
    TEST_ASSERT_TRUE_MESSAGE(calls < 1000, g);
    TEST_ASSERT_EQUAL_UINT32(before, hostMillis);
  }
}

static void test_fuzz_random_arguments(void){
  uint32_t seed = 515;
  auto rnd = [&]() { seed = seed * 1103515245u + 12345u; return (seed >> 16) & 0x7fff; };
  const char* sel[] = {"[time]", "[Main]", "[,]", "[", "[Main.watts.d9,Volts.hz]", "[time.iso.local,Total.wh]", "[a.b.c]", "[]", "[[Main]]"};
  const char* tm[] = {"d", "s", "s-1h", "M-1M", "y", "w-2w", "2026-11-23", "2026-11-23T25:00:00", "1795392000", "1795392000000",
                      "x", "", "d-99999d", "2099-12-31T23:59:59Z", "s+5s", "-1", "2000"};
  const char* grp[] = {"1h", "5s", "auto", "all", "1M", "1y", "3w", "0", "x", "10", "1m", "-5"};
  const char* fmt[] = {"json", "csv", "CSV", "bad"};
  const char* mis[] = {"null", "zero", "skip", "x"};
  for(int iter = 0; iter < 1500; iter++){
    server.args.clear();
    server.args["select"] = sel[rnd() % 9]; server.args["begin"] = tm[rnd() % 17]; server.args["end"] = tm[rnd() % 17];
    server.args["group"] = grp[rnd() % 12]; server.args["format"] = fmt[rnd() % 4];
    if(rnd() % 2) server.args["missing"] = mis[rnd() % 4];
    if(rnd() % 2) server.args["header"] = (rnd() % 2) ? "yes" : "no";
    if(rnd() % 3 == 0) server.args["limit"] = (rnd() % 2) ? "none" : std::to_string(1 + rnd() % 50);
    CSVquery q;
    if(q.setup()) run(q);
  }
}

// B120: group=1s..4s (the suffix skipped the multiple-of-5 check) gave a row and an unterminated array:
// refused now, like group=3. begin=YYYY-MM was a month late (the month was adjusted only with -DD).
static void test_group_and_month_parsing(void){
  for(const char* g : {"1s", "2s", "3s", "4s", "7s"}){
    std::string r = query({{"select", "[time,Main.watts]"}, {"begin", U(T0)}, {"end", U(T0 + 60)}, {"group", g}, {"format", "json"}}, false);
    TEST_ASSERT_TRUE_MESSAGE(r.find("FAIL:") == 0, g);
  }
  query({{"select", "[time,Main.watts]"}, {"begin", U(T0)}, {"end", U(T0 + 60)}, {"group", "10s"}, {"format", "json"}});
  std::string m = query({{"select", "[time.utc.unix]"}, {"begin", "2026-11"}, {"end", "2026-11-01T00:10:00Z"}, {"group", "5m"},
                         {"format", "json"}});
  JsonDocument d; TEST_ASSERT_FALSE(deserializeJson(d, m));
  TEST_ASSERT_TRUE(d.size() > 0);
  struct tm want{}; want.tm_year = 2026 - 1900; want.tm_mon = 10; want.tm_mday = 1;
  TEST_ASSERT_EQUAL_UINT32_MESSAGE((uint32_t)timegm(&want), d[0][0].as<uint32_t>(), "begin=2026-11 isn't 1 Nov 2026");
}

// A dot at the end of a column is an empty method: skip it, like one in the middle.
static void test_empty_methods(void){
  auto run = [](const char* select){
    return query({{"select", select}, {"begin", U(T0)}, {"end", U(T0 + 3600)}, {"group", "1h"}, {"format", "json"}});
  };
  for(const char* columns : {"[Main.watts.]", "[Main.watts..]", "[Main..watts]", "[Main.]", "[Main..]"})
    TEST_ASSERT_EQUAL_STRING_MESSAGE(run("[Main.watts]").c_str(), run(columns).c_str(), columns);
  TEST_ASSERT_EQUAL_STRING(run("[time.utc.unix,Main.wh.d3,Total]").c_str(), run("[time.utc.unix.,Main.wh.d3.,Total.]").c_str());
  query({{"select", "[Main.furlongs.]"}, {"begin", U(T0)}, {"end", U(T0 + 3600)}, {"group", "1h"}}, false);
}

// S33: the number of select= columns is bounded (each is an allocation, and freeing the list recursed
// once per column on the 4 KB stack): 400 columns are refused, 64 still work.
static void test_column_count_bounded(void){
  std::string many = "["; for(int i = 0; i < 400; i++) many += i ? ",time" : "time"; many += "]";
  std::string r = query({{"select", many}, {"begin", U(T0)}, {"end", U(T0 + 3600)}, {"group", "1h"}}, false);
  TEST_ASSERT_TRUE_MESSAGE(r.find("FAIL:") == 0, r.c_str());
  std::string ok = "["; for(int i = 0; i < 64; i++) ok += i ? ",Main.watts" : "time"; ok += "]";
  query({{"select", "[Main" + std::string(5000, '.') + "]"}, {"begin", U(T0)}, {"end", U(T0 + 3600)}, {"group", "1h"}}, false);
  query({{"select", ok}, {"begin", U(T0)}, {"end", U(T0 + 3600)}, {"group", "1h"}});
}

// S34: missing=skip over a long range with no data (years before the log) writes nothing for a long
// time: the loop must yield so the watchdog doesn't restart the device.
static void test_skip_over_empty_range_yields(void){
  // Day groups (variable length) are read through, yielding every 256: 8 years before the log.
  hostYields = 0;
  query({{"select", "[time,Main.watts]"}, {"begin", U(T0 - 8 * 365 * 86400)}, {"end", U(T0 + 86400)}, {"group", "1d"},
         {"missing", "skip"}, {"format", "json"}});
  TEST_ASSERT_TRUE_MESSAGE(hostYields >= 8 * 365 / 256 - 1, "the query skipped years of groups without yielding");
  // Fixed-length groups jump to the first record: the same output as starting there, and fast.
  std::string early = query({{"select", "[time.utc.unix,Main.watts]"}, {"begin", U(T0 - 3 * 365 * 86400 + 5)}, {"end", U(T0 + 600)},
                             {"group", "5s"}, {"missing", "skip"}, {"format", "json"}});
  std::string atLog = query({{"select", "[time.utc.unix,Main.watts]"}, {"begin", U(T0)}, {"end", U(T0 + 600)},
                             {"group", "5s"}, {"missing", "skip"}, {"format", "json"}});
  TEST_ASSERT_EQUAL_STRING(atLog.c_str(), early.c_str());
}

static void test_hole_and_bad_measurements(){
  auto file = SD.data("/iotawatt/iotalog.log");
  auto sample = [&](){
    return query({{"select", "[Main.watts]"}, {"begin", U(T0)}, {"end", U(T0+20)}, {"group", "5s"}});
  };
  IotaLogRecord r;
  file->readAt(256, (uint8_t*)&r, sizeof r);
  r.UNIXtime = 0; file->writeAt(256, (uint8_t*)&r, sizeof r); // hole: readKey returns the preceding sample
  std::string hole = sample();
  r.UNIXtime = T0+5; r.accum1[1] = INFINITY; file->writeAt(256, (uint8_t*)&r, sizeof r);
  std::string nonfinite = sample();
  r.accum1[1] = 1; r.logHours = 1; file->writeAt(256, (uint8_t*)&r, sizeof r);
  std::string backwards = sample();
  buildLog();
  TEST_ASSERT_EQUAL_STRING("[[null],[100],[100],[100]]", hole.c_str());
  TEST_ASSERT_EQUAL_STRING("[[null],[null],[100],[100]]", nonfinite.c_str());
  TEST_ASSERT_EQUAL_STRING("[[1],[null],[100],[100]]", backwards.c_str());
}

static void test_iso8601_exhaustive_and_boundaries(void){
  auto checkEpoch = [](uint32_t epoch){
    char got[20], want[32];
    CSVquery::formatISO8601(epoch, got);
    time_t t = static_cast<time_t>(epoch);
    struct tm* g = gmtime(&t);
    TEST_ASSERT_NOT_NULL(g);
    strftime(want, sizeof want, "%FT%T", g);
    TEST_ASSERT_EQUAL_STRING(want, got);
  };
  // Exhaustive day-by-day parity across the entire uint32_t epoch span:
  // 1970-01-01T00:00:00 through 2106-02-07T06:28:15 (49,711 days).
  for(uint32_t day = 0; day < 49710u; ++day){
    uint32_t base = day * 86400u;
    checkEpoch(base);                  // 00:00:00
    checkEpoch(base + 45296u);         // 12:34:56
    checkEpoch(base + 86399u);         // 23:59:59
  }
  // Exact 2038, 2100 (non-leap century), 2104 (leap), and 2106 uint32_t max edges.
  const uint32_t edges[] = {
    0u, 1u, 86399u, 86400u,
    951696000u, 951782399u, 951782400u,             // 2000-02-28 .. 2000-02-29 .. 2000-03-01 (400-yr leap)
    0x7FFFFFFEu, 0x7FFFFFFFu, 0x80000000u, 0x80000001u, // 2038-01-19T03:14:06..09
    4107455999u, 4107456000u, 4107542399u, 4107542400u, // 2100-02-27..28 -> 2100-03-01 (non-leap century)
    4233686400u, 4233772800u,                       // 2104-02-29 -> 2104-03-01 (leap)
    0xFFFFFFFEu, 0xFFFFFFFFu                        // 2106-02-07T06:28:14..15
  };
  for(uint32_t e : edges) checkEpoch(e);

  // End-to-end CSVquery ISO output across US spring-forward and fall-back DST boundaries and leap day.
  tzRule usEast{};
  usEast.begPeriod.month = 3; usEast.begPeriod.weekday = 1; usEast.begPeriod.instance = 2; usEast.begPeriod.time = 120;
  usEast.endPeriod.month = 11; usEast.endPeriod.weekday = 1; usEast.endPeriod.instance = 1; usEast.endPeriod.time = 120;
  usEast.adjMinutes = 60;
  localTimeDiff = -300;                // UTC-5 (EST)
  timezoneRule = &usEast;

  auto checkIsoQuery = [&](uint32_t utcStart, const char* wantLocalJson, const char* wantUtcCsv){
    SD.reset();
    Current_log.~IotaLog(); new (&Current_log) IotaLog(256, 5, 365, 24);
    Current_log.begin("/iotawatt/iotalog.log");
    IotaLogRecord r{};
    for(int i = 0; i <= 2; ++i){
      r.UNIXtime = utcStart + uint32_t(i) * 3600u;
      r.logHours = i;
      r.accum1[0] = 120.0 * i;
      r.accum1[1] = 100.0 * i;
      r.accum2[1] = 100.0 * i;
      Current_log.write(&r);
    }
    hostUTC = utcStart + 7200u;
    std::string lj = query({{"select", "[time.iso,Main.watts]"}, {"begin", U(utcStart)},
                            {"end", U(utcStart + 7200u)}, {"group", "1h"}, {"format", "json"}});
    TEST_ASSERT_EQUAL_STRING(wantLocalJson, lj.c_str());
    std::string uc = query({{"select", "[time.utc.iso,Main.watts]"}, {"begin", U(utcStart)},
                            {"end", U(utcStart + 7200u)}, {"group", "1h"}, {"format", "csv"}});
    TEST_ASSERT_EQUAL_STRING(wantUtcCsv, uc.c_str());
  };

  // Spring forward: 2024-03-10 06:00Z (01:00 EST) -> 07:00Z (03:00 EDT)
  checkIsoQuery(1710050400u,
      "[[\"2024-03-10T01:00:00\",100],[\"2024-03-10T03:00:00\",100]]",
      "2024-03-10T06:00:00, 100\r\n2024-03-10T07:00:00, 100");
  // Fall back: 2024-11-03 05:00Z (01:00 EDT) -> 06:00Z (01:00 EST)
  checkIsoQuery(1730610000u,
      "[[\"2024-11-03T01:00:00\",100],[\"2024-11-03T01:00:00\",100]]",
      "2024-11-03T05:00:00, 100\r\n2024-11-03T06:00:00, 100");
  // Leap day boundary: 2024-02-29T23:00:00Z -> 2024-03-01T00:00:00Z
  localTimeDiff = 0; timezoneRule = nullptr;
  checkIsoQuery(1709247600u,
      "[[\"2024-02-29T23:00:00\",100],[\"2024-03-01T00:00:00\",100]]",
      "2024-02-29T23:00:00, 100\r\n2024-03-01T00:00:00, 100");

  buildLog();
}

// The live log ends at now. A wall-clock round trip put both endpoints
// of HA's poll an hour beyond the newest sample on the first pass.
static void test_dst_live_and_calendar(){
  tzRule rule; rule.adjMinutes = 60; rule.begPeriod.time = 120;
  timezoneRule = &rule;
  for(bool south : {false, true}){
    localTimeDiff = south ? 570 : -300; // Adelaide and New York
    rule.begPeriod.month = south ? 10 : 3; rule.begPeriod.instance = south ? 1 : 2;
    rule.endPeriod.month = south ? 4 : 11; rule.endPeriod.time = south ? 180 : 120;
    for(bool fall : {true, false}){
      const uint32_t day = south ? (fall ? 1775309400 : 1791037800) : (fall ? 1793505600 : 1772946000);
      const uint32_t change = day + (south && fall ? 3 : 2) * 3600;
      Current_log.end(); SD.reset(); Current_log.begin("/current.log");
      auto sample = [&](uint32_t t){
        hostUTC = t; hostLocalTime = UTC2Local(t);
        IotaLogRecord r; r.UNIXtime = t; r.logHours = (t - day) / 3600.0;
        r.accum1[1] = 1200 * r.logHours; r.accum1[0] = 120 * r.logHours;
        TEST_ASSERT_EQUAL(0, Current_log.write(&r));
      };
      sample(day);
      for(auto now : {change - 1800, change + 1800}){
        sample(now - 30); sample(now);
        auto live = query({{"select","[Volts.volts,Main.watts]"},{"begin","s-30s"},{"end","s"},{"group","30s"}});
        TEST_ASSERT_EQUAL_STRING("[[120,1200]]", live.c_str());
        auto start = [](const char* begin){
          return query({{"select","[time.utc.unix]"},{"begin",begin},{"end","s"},{"group","all"}});
        };
        TEST_ASSERT_EQUAL_STRING(("[[" + U(now - 7200) + "]]").c_str(), start("s-2h").c_str());
        TEST_ASSERT_EQUAL_STRING(("[[" + U(now - 1800) + "]]").c_str(), start("h").c_str());
      }
      sample(day + (fall ? 25 : 23) * 3600);
      sample(hostUTC + 86400);
      auto days = query({{"select","[Main.wh]"},{"begin","w"},{"end","d"},{"group","1d"}});
      TEST_ASSERT_EQUAL_STRING(fall ? "[[30000],[28800]]" : "[[27600],[28800]]", days.c_str());
    }
    if(!south){
      query({{"select","[time]"},{"begin","2026-03-08T02:30"},{"end","2026-03-08T03:30"},{"group","all"}}, false);
    }
  }
  timezoneRule = nullptr;
}

// Five divides UINT32_MAX, but a ten-second log would round this begin back to 4.
static void test_range_rounding_overflow(){
  Current_log.~IotaLog(); new (&Current_log) IotaLog(256,10,365,24);
  query({{"select", "[time.utc.unix]"}, {"begin", "4294967291"}, {"end", "4294967295"}, {"group", "all"}}, false);
}

int main(int, char**){
  setenv("TZ", "UTC", 1); tzset();                        // mktime() as on the device (no TZ: UTC)
  struct tm t{}; t.tm_year = 2026 - 1900; t.tm_mon = 10; t.tm_mday = 23; T0 = (uint32_t)timegm(&t);
  for(int i = 0; i < 2; i++){ chans[i] = new IotaInputChannel(i); chans[i]->_vmult = 1; chans[i]->active(true); }
  chans[0]->_type = channelTypeVoltage; chans[0]->_name = charstar("Volts");
  chans[1]->_type = channelTypePower;   chans[1]->_name = charstar("Main");
  inputChannel = chans; maxInputs = 2;
  JsonDocument od; deserializeJson(od, "[{\"name\":\"Total\",\"units\":\"Watts\",\"script\":\"@1\"}]");
  delete outputs; outputs = new ScriptSet(od.as<JsonArray>());
  buildLog();
  UNITY_BEGIN();
  RUN_TEST(test_empty_methods);
  RUN_TEST(test_hole_and_bad_measurements);
  RUN_TEST(test_hourly_json_with_header);
  RUN_TEST(test_total_coverage);
  RUN_TEST(test_units_and_decimals);
  RUN_TEST(test_csv_daily_and_raw);
  RUN_TEST(test_group_auto);
  RUN_TEST(test_dates_and_relative_times);
  RUN_TEST(test_unsigned_continuations);
  RUN_TEST(test_calendar_across_2038);
  RUN_TEST(test_reject_wrapped_ranges);
  RUN_TEST(test_limit_marker);
  RUN_TEST(test_time_budget);
  RUN_TEST(test_missing_data_modes);
  RUN_TEST(test_group_and_month_parsing);
  RUN_TEST(test_column_count_bounded);
  RUN_TEST(test_skip_over_empty_range_yields);
  RUN_TEST(test_show_series);
  RUN_TEST(test_invalid_requests);
  RUN_TEST(test_groups_always_advance);
  RUN_TEST(test_iso8601_exhaustive_and_boundaries);
  RUN_TEST(test_fuzz_random_arguments);
  RUN_TEST(test_dst_live_and_calendar);
  RUN_TEST(test_range_rounding_overflow);
  RUN_TEST(test_group_auto_without_current);
  return UNITY_END();
}
