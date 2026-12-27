#pragma once
// Include first, in a single native test translation unit. Keep the actual
// scheduler, UTC map, storage, accounting and reset ledger in the same loop.
#define IOTAWATT_HOST_TIMEWARP
#define IotaWatt_h
#include <arpa/inet.h>
#include <cerrno>
#include <csignal>
#include <sys/wait.h>
#include <unistd.h>
#include <unity.h>
#include "host_datalog_deps.h"
#include "host_ntp_io.h"
#include "RTC.cpp"
#include "IotaLog.cpp"
#include "IotaScript.cpp"
#include "timeRules.cpp"
#include "utilities.cpp"
#include "splitstr.cpp"
#include "iotaInputChannel.cpp"
#include "dataLog.cpp"

#ifndef IOTAWATT_BUILD_UTC
#define IOTAWATT_BUILD_UTC 1797033600UL // 2026-12-12
#endif
static RTC rtc;
static bool RTClowBat, powerFailRestart;
static uint32_t programStartTime, wifiConnectTime, timeSynchInterval = 3600;
static const char* ntpServers = nullptr;
static bool rotateLogs(uint32_t){ return false; }
#include "timeServices.cpp"

namespace Warp {
// The 32-bit counters can wrap together, independently of six-week uptime.
static void start(uint64_t uptime = 0, uint32_t ms = 0u - 600000u, uint32_t us = 0u - 600000000u){
  hostMillis = uptime;
  hostMillisOffset = ms - uint32_t(uptime);
  hostMicros = us;
  bingoTime = 0;
}
static void advance(uint64_t ms){
  hostMillis += ms;
  hostMicros += uint32_t(ms * 1000);
}
static uint32_t visitMs;
static float watts = 3600;
}
static uint32_t lastCrossUs;
static void samplePower(int channel, int){
  Warp::advance(Warp::visitMs);
  inputChannel[channel]->setPower(Warp::watts, Warp::watts);
  lastCrossUs = micros();
}
static void setLedState(){}
static void wifiPortalPoll(){}
static void authRequestReset(){}
static void authConsole(){}
static void wifiRefreshName(){}
static bool updateConfig(){ return false; }
static bool serverAvailable;
static uint8_t getNewConfig;
static struct { unsigned visits; void handleClient(){ ++visits; } } server;
static serviceBlock* serviceQueue;
#include "Loop.cpp"

namespace Warp {
// Give each trace a cold dataLogStep (function statics) and clean fake SD.
// Fork before creating services. A crash or sanitizer exit fails the parent.
static void isolated(void (*traceBody)(), const char* known = nullptr){
  constexpr int assertionFailed = 78;
  fflush(nullptr);
  pid_t child = fork();
  TEST_ASSERT_TRUE(child >= 0);
  if(!child){
    alarm(30); // real seconds, independent of the simulated clocks
    if(TEST_PROTECT()){
      start();
      Boot::begin(Boot::PowerOn, "warp");
      sampling = RTCrunning = false;
      traceBody();
      exit(0);
    }
    puts("");
    exit(assertionFailed);
  }
  int status;
  pid_t result;
  do { result = waitpid(child, &status, 0); } while(result < 0 && errno == EINTR);
  TEST_ASSERT_EQUAL_INT(child, result);
  if(WIFSIGNALED(status) && WTERMSIG(status) == SIGALRM) TEST_FAIL_MESSAGE("trace timed out");
  if(WIFEXITED(status) && WEXITSTATUS(status) == assertionFailed){
    // The child printed Unity's assertion. Count it without emitting a second failure.
    Unity.CurrentTestFailed = 1;
    return;
  }
  if(known && WIFEXITED(status) && WEXITSTATUS(status) == 77) TEST_IGNORE_MESSAGE(known);
  TEST_ASSERT_TRUE_MESSAGE(WIFEXITED(status) && !WEXITSTATUS(status), "trace failed in child");
}

static void at(uint64_t ms){
  TEST_ASSERT_TRUE(ms >= monotonicMillis());
  advance(ms - monotonicMillis());
  loop(); // one visit, at most one dispatch, even if several services are overdue
}
static void step(uint32_t epoch){
  applyClock(monotonicMillis(), {TP::Step, int64_t(epoch) * 1000});
}
// Script a PCF8523 register snapshot at the instant of a read. Use the host
// calendar, not firmware DateTime, to generate the independent BCD input.
static void snapshot(time_t epoch, bool lostPower = false){
  tm t{};
  gmtime_r(&epoch, &t);
  auto bcd = [](int n){ return (n / 10) * 16 + n % 10; };
  auto r = Wire.reg;
  r[3] = bcd(t.tm_sec) | (lostPower ? 0x80 : 0);
  r[4] = bcd(t.tm_min);
  r[5] = bcd(t.tm_hour);
  r[6] = bcd(t.tm_mday);
  r[7] = t.tm_wday;
  r[8] = bcd(t.tm_mon + 1);
  r[9] = bcd(t.tm_year - 100);
}
// Resolve an outstanding request, echo its nonce and supply the low 32 bits
// of the transmit seconds. The real service decides which era and peer to trust.
static void reply(ip_addr_t ip, uint32_t epoch){
  TEST_ASSERT_TRUE(ntp.phase == Resolving && dns);
  dns(nullptr, &ip, cookie);
  TEST_ASSERT_NOT_NULL(serviceQueue);
  at(serviceQueue->scheduleTime);
  TEST_ASSERT_TRUE(ntp.phase == Waiting && onPacket);
  packet.data[0] = 0x24;
  packet.data[1] = 1;
  memcpy(packet.data + 24, packet.data + 40, 8);
  uint32_t tx = htonl(epoch + 2208988800u);
  memcpy(packet.data + 40, &tx, 4);
  memset(packet.data + 44, 0, 4);
  onPacket(nullptr, &pcb, &packet, &ip, 123);
  TEST_ASSERT_NOT_NULL(serviceQueue);
  at(serviceQueue->scheduleTime);
}
}
