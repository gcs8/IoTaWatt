#pragma once
#include <Arduino.h>
#include <functional>

enum priorities: byte { priorityLow=2,
                        priorityLM=3,
                        priorityML=4,
                        priorityMed=5,
                        priorityMH=6,
                        priorityHM=7,
                        priorityHigh=8
                      };
typedef std::function<uint32_t(struct serviceBlock*)> Service;
struct serviceBlock {                  // Scheduler/Dispatcher list item (see comments in Loop)
  serviceBlock* next;                  // Next serviceBlock in list
  uint64_t scheduleTime;               // Monotonic deadline while queued
  Service service;                     // the Service function
  void *serviceParm;                   // Service specific parameter
  priorities priority;                 // All things equal tie breaker
  uint8_t   taskID;
  serviceBlock(){next=NULL; scheduleTime=1; priority=priorityMed; service=NULL; taskID=0;}
};

serviceBlock* NewService(Service, const uint8_t taskID=0, void* parm=0);
void      AddService(struct serviceBlock*);
void      retireLogServices();
