#include "IotaWatt.h"
#include "monotonic.h"
#include "liveLogs.h"
#include "health.h"
#ifdef IOTAWATT_LAB
#include "lab.h"
#endif

static serviceBlock* waitingForUTC;
// Called only by the recovery service, never from a file callback. Remove
// both scheduled and clock-parked instances before reseeding the pair.
void retireLogServices(){
  for(auto head : {&serviceQueue, &waitingForUTC}){
    for(auto link = head; *link; ){
      auto item = *link;
      if(item->taskID == T_datalog || item->taskID == T_history){
        *link = item->next;
        delete item;
      } else link = &item->next;
    }
  }
}
uint64_t sampleAttempts; // Includes no-voltage visits, unlike completed AC cycles.
 
void loop()
{
  static int lastChannel = 0;

  /******************************************************************************
   * The main loop is very simple:
   * 
   *  Set the LED state.
   *  Sample a channel.
   *  Run the Wifi Server.
   *  Check for and update a new config
   *  Run next dispatchable service if there is one
   * 
   ******************************************************************************/

#ifdef IOTAWATT_LAB
  SdMedia::Visit visit;
#endif
  SdMedia::startVisit();
  Boot::storageEvents();
  if(Boot::progress.reportStorageHeld){
    Boot::progress.reportStorageHeld = false;
    log("StorageHeld: DataStall restarts paused until a durable Current write.");
  }
  samplerHealth.visit(millis());
  setLedState();

  // If there are Inputs and next crossing is close ("bingo time"),
  // sample a cycle. 

  if(!bingoTime || int32_t(micros() - bingoTime) >= 0){

    // Determine next channel to sample.

    trace(T_LOOP,1,lastChannel);
    int nextChannel = lastChannel;
    for(int i = 0; i < maxInputs; i++){
      nextChannel = (nextChannel + 1) % maxInputs;
      if(inputChannel[nextChannel]->isActive()) break;
    }
    if(!maxInputs || !inputChannel[nextChannel]->isActive()){
      // No crossing to wait for. Give services (including those checking bingoTime) a slice.
      sampling = false;
      // Only startup waits for sampling. Don't cancel a pending writer,
      // terminal log failure or the independent stopped-media deadline.
      if(SdMedia::canWrite() && !Boot::progress.logSeeded && !logFailed)
        Boot::progress.logExpected = false;
      bingoTime = micros() + 6333;
    }
    else {
      trace(T_LOOP,2,nextChannel);
      ESP.wdtFeed();
      ++sampleAttempts;
      uint32_t begin = micros();
      samplePower(nextChannel, 0);
      samplerHealth.sampleUs += uint32_t(micros()-begin);
      ESP.wdtFeed();
      bingoTime = lastCrossUs + (int(frequency) > 25 ? 500000 / int(frequency) - 2000 : 6333);
#ifdef IOTAWATT_XFER
      // A missing VT costs a full crossing timeout on every visit. Only
      // slow the probes while *all* active inputs report NoVoltage. A
      // good reading or any other fault restores normal cadence at once.
      if(Xfer::probing()) bingoTime = micros() + 200000;
#endif
      if(nextChannel <= lastChannel) sampling = true;
      lastChannel = nextChannel;
    }
  }

  // Give web server a shout out.
  // serverAvailable will be false if there is a request being serviced by
  // an Iota SERVICE.

  yield();
  ESP.wdtFeed();
  trace(T_LOOP,3);
  wifiPortalPoll();
  if(serverAvailable){
    // A parked POST owns the core client, upload buffer and Digest
    // decision. Each visit still samples first and dispatches below.
#ifdef CORE_3_0
    if(!webPollEdit())
#endif
    {
      authRequestReset();
      server.handleClient();
    }
    trace(T_LOOP,3);
    yield();
  }
  authConsole();                        // physical-access recovery command (README)

  // Config is updated asynchronously in web-server ISRs.
  // Upon closing an updated config file, getNewConfig is set.
  // Process that config here.
  
  // It stays set if the saved file couldn't be read. Try that again a few
  // times, 2 seconds apart, and not while the card is being recovered.

  static uint8_t configTries;
  static uint32_t configTried;
  if(getNewConfig && SdMedia::ready() && (!configTries || uint32_t(millis() - configTried) >= 2000)){
    trace(T_LOOP,4);
    if(updateConfig()){
      wifiRefreshName();
      validConfig = true;    // allow series discovery after repairing a bad startup config
      trace(T_LOOP,4);
    }
    else if(!getNewConfig || ++configTries == 5){
      getNewConfig = false;
      log("Config update failed.");
    }
    if(!getNewConfig) configTries = 0;
    configTried = millis();
  }

// If the head of the service queue is dispatchable
// Find the highest priority Service that is dispatchable.
// Remove it from the serviceQueue
// call it
// Reschedule it.

  while(timeValid && waitingForUTC){
    auto pending = waitingForUTC;
    waitingForUTC = pending->next;
    AddService(pending);
  }
#ifdef IOTAWATT_LAB
  Lab::dnsPoll();
#endif
  const uint64_t now = monotonicMillis();
  // Arm even if the logger never wins a dispatch. No SD services before mount.
  if(!Boot::progress.logExpected && hasSD && timeValid && sampling) Boot::progress.watch(now);
  if(int32_t(bingoTime - micros()) > 0 && serviceQueue && serviceQueue->scheduleTime <= now){
    serviceBlock** selected = &serviceQueue;
    for(auto link = &serviceQueue; *link && (*link)->scheduleTime <= now; link = &(*link)->next){
      if((*link)->priority > (*selected)->priority) selected = link;
    }
    serviceBlock* selPtr = *selected;
    *selected = selPtr->next;
    ESP.wdtFeed();
    trace(T_LOOP,5,selPtr->taskID);
    trace(T_LOOP,6,4);
    selPtr->scheduleTime = selPtr->service(selPtr);
    Boot::dispatched();
    yield();
    trace(T_LOOP,6,6);
    if(selPtr->scheduleTime > 0){
      AddService(selPtr); 
    } else {
      delete selPtr;    
    }
  }
#ifdef IOTAWATT_XFER
  // Don't spend a due service's slice on SD import, even if it ran quickly.
  else if(Xfer::busy()) Xfer::poll(bingoTime,serviceQueue);
#endif
}

/*****************************************************************************************************

                                    End of main Loop

             
 * Scheduler/Dispatcher support functions.
 * 
 * The main loop steps through and samples the channels at the millisecond level.  It invokes samplePower()
 * which samples one or more waves and updates the corresponding data buckets.  After each sample, there 
 * are a few milliseconds before the next AC zero crossing, so we try to do everything else during that
 * interval. Bingo time is set as the micros() time when sampling should be resumed.
 * 
 * The WiFi server is invoked each time through the loop to check for work.
 * 
 * Other activities are organized as Services that are scheduled and dispatched in Loop during the half-cycle
 * downtime. This mechanism schedules at a resolution of one millisecond, and dispatches during the optimal 
 * time period between AC cycles.  To preserve context and synchonization, each Service is coded as a 
 * state-machine. They must be well behaved and should try to run for less than a few milliseconds and/or
 * relinquish at Bingo time. That isn't always possible and doesn't do any real harm if they run over
 * occasionally as it just reduces the sampling frequency a bit.
 * 
 * Services return a value that is used to set their reschedule time as follows:
 * 0 - Do not reschedule, deallocate the Service Block.
 * 1 - Set to redispatch immediately.
 * 2-1000 value is milliseconds to delay before redispatch.
 * > 1000 value is UNIXtime of requested redispatch.
 * So if a service just wants to relinquish in deference to sampling but is not finished with its
 * business, just reeturn 1 to be redispatched at the next available opportunity.
 * 
 * The schedule itself is kept as an ordered list of control blocks in ascending order of time + priority
 * called serviceQueue. Loop invokes the service with the highest priority that is dispatchable.
 * 
 * The following two functions are used to maintain the serviceQueue.
 * 
 * NewService creates a new serviceBlock that is immediately dispatchable. This is used to create an
 * instance of a Service and is mostly used at startup.  Ad-hoc Services can be created as well at any
 * time and they can terminate by simply returning zero.
 * 
 * AddService is the workhorse.  It inserts a serviceBlock into the serviceQueue in the appropriate
 * order based on its scheduleTime and priority.  When Services are dispatched, they are removed 
 * from the serviceQueue and then reinserted into the serviceQueue upon return using AddService.
 * 
 ********************************************************************************************************/

serviceBlock* NewService(Service serviceFunction, const uint8_t taskID, void* parm){
    serviceBlock* newBlock = new serviceBlock;
    newBlock->service = serviceFunction;
    newBlock->taskID = taskID;
    newBlock->serviceParm = parm;
    AddService (newBlock);
    return newBlock;
  }

void AddService(struct serviceBlock* newBlock){
  // Convert once at enqueue. A subsequent wall-clock step must not park
  // the logger (it needs to run its clock-behind check and feed its WDT).
  const uint32_t when = newBlock->scheduleTime;
  // Before sync, UTCtime()+N uses tagged uptime seconds. Park actual
  // calendar deadlines (2001 onward) until they can be converted.
  if(!timeValid && when >= 1000000000UL){
    newBlock->next = waitingForUTC;
    waitingForUTC = newBlock;
    return;
  }
  const uint64_t now = monotonicMillis();
  if(when <= 1000) newBlock->scheduleTime = now + (when == 1 ? 0 : when);
  else newBlock->scheduleTime = when <= UTCtime() ? now : millisAtUTCTime(when);

  auto link = &serviceQueue;
  while(*link && (*link)->scheduleTime <= newBlock->scheduleTime){
    if((*link)->scheduleTime == newBlock->scheduleTime && (*link)->priority < newBlock->priority) break;
    link = &(*link)->next;
  }
  newBlock->next = *link;
  *link = newBlock;
}
