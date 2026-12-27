#pragma once
#include "theme.h"
// Shared by initial setup and recovery. Only the HTTP routes are one-shot.
static void installSDUsers(){
  registerSDRoutes();
  NewService(dataLog, T_datalog);
  NewService(historyLog, T_history);
}

static void detachSDUsers(bool replacement){
  retireLogServices();
  extern bool synchronized;
  synchronized = false;
  for(auto s = integrations->first(); s; s = s->next()){
    auto instance = static_cast<integrator*>(s->getParm());
    if(!instance) continue;
    if(replacement) instance->end(false); // abandon, never unlink on another card
    else instance->remount();
  }
  if(!replacement) return;
  getNewConfig = validConfig = sampling = webuiFromSD = false;
  Theme::device[0] = 0;
  metricsAccess() = MetricsAccess::Off;
  Boot::progress.logSeeded = false;
  Boot::progress.logPending = Boot::progress.haveRecord = Boot::progress.tracking = false;
  for(auto names = get_uploader_list(); *names; ++names) delete_uploader(*names);
  if(PVoutput){ PVoutput->end(); PVoutput = nullptr; }
  delete integrations;
  integrations = new ScriptSet();
  delete outputs;
  outputs = new ScriptSet();
  for(int i = 0; i < maxInputs; ++i){
    inputChannel[i]->reset();
    inputChannel[i]->~IotaInputChannel();
    new(inputChannel[i]) IotaInputChannel(i);
    StatCursor::at(i) = {};
  }
}

static void resumeSDUsers(bool){
  logFailed = false;
  bool active = false;
  for(int i=0; i < maxInputs; ++i) active |= inputChannel[i]->isActive();
  if(!timeValid || !active) Boot::progress.logExpected = false;
  installSDUsers();
  wifiRefreshName();
  endLedCycle();
  if(!validConfig) setLedCycle(LED_BAD_CONFIG);
}
