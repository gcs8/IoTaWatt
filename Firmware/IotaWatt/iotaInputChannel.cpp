#ifdef IOTAWATT_HOST_TEST
#include "host_channel_deps.h"          // host unit tests (Firmware/test/shim)
#else
#include <IotaWatt.h>
#endif

uint16_t IotaInputChannel::cappedAges;

void IotaInputChannel::reset(){
    delete[] _name;
	_name = nullptr;
    delete[] _model;
	_model = nullptr;
	_vchannel = 0;
	_burden = 0;
    _calibration = 0;
    _phase = 0;
    _p50 = nullptr;
    _p60 = nullptr;
	_active = false;
    _reversed = false;
    _signed = false; 
    _reverse = false;
    _double = false;
    _sampleGapMs = 0;
    dataBucket.value1 = dataBucket.value2 = 0; // no stale load on reactivation
    _sampleFault = SampleOK;
    _holdCycles = _missedVisits = 0;
}

void IotaInputChannel::ageBuckets(uint32_t timeNow) {
    // Signed modular distance accepts a millis wrap but not a stale caller.
    int32_t elapsed = int32_t(timeNow - dataBucket.timeThen);
    if(elapsed <= 0) return;
    dataBucket.timeThen = timeNow;
    // Logger ticks during a fault and the first good sample only move time.
    if(_sampleFault != SampleOK) return;
    // Even the slow logger normally ages every few seconds. Never project
    // one instantaneous reading over an arbitrarily long scheduling gap.
    if(elapsed > 3600000){
        elapsed = 3600000;
        cappedAges |= 1u << _channel;
    }
    double elapsedHrs = double(elapsed) / 3600000E0;
    dataBucket.accum1 += dataBucket.value1 * elapsedHrs;
    dataBucket.accum2 += dataBucket.value2 * elapsedHrs;
}

void IotaInputChannel::setVoltage(float volts){
    if(_type != channelTypeVoltage) return;
    dataBucket.volts = volts;
    ageBuckets(millis());
    _sampleFault = SampleOK;
    _holdCycles = _missedVisits = 0;
}

void IotaInputChannel::setHz(float Hz){
    if(_type != channelTypeVoltage) return;
    dataBucket.Hz = Hz;
}

void IotaInputChannel::setPower(float watts, float VA){
    if(_type != channelTypePower) return;
    // A full sweep of 15 inputs at 50 Hz normally takes under a second.
    // Stats and Current can advance timeThen without sampling this input.
    constexpr uint32_t normalMs = 1000;
    const uint32_t now = millis();
    const uint32_t elapsed = now - _lastPowerMs;
    _lastPowerMs = now;
    if(elapsed > normalMs){
        // Finish the gap at the previous W and VA, just as a logger tick
        // would. ageBuckets still suppresses billing through ADC faults.
        _sampleGapMs += elapsed - normalMs;
        ageBuckets(now);
    }
    dataBucket.watts = watts;
    dataBucket.VA = VA;
    if(elapsed <= normalMs) ageBuckets(now); // normal end-of-cycle estimator
    _sampleFault = SampleOK;
    _holdCycles = _missedVisits = 0;
}

float IotaInputChannel::getPhase(const float var){
    float frequency;
    float phase = _phase;                                   
    if(_type == channelTypeVoltage){
        frequency = dataBucket.Hz;
    } else {
        frequency = inputChannel[_vchannel]->dataBucket.Hz;
    }
    if(frequency < 55 && _p50){
        phase = lookupPhase(_p50, var);
    }
    if(frequency >= 55 && _p60){
        phase = lookupPhase(_p60, var);
    }

            // Pre 5.0 PCB had 10uF capacitor on channel 0
            // Add capacitive shift if so

    if(_channel == 0 && deviceMajorVersion < 5){
        phase += (frequency >= 55) ? 1.45 : 1.71;
    }
    return phase;
}

float IotaInputChannel::lookupPhase(int16_t* pArray, const float var){
    int16_t* array = pArray;
    float scaled = var * 100;                       // was int16_t intVar = var * 100: UB above 327.67 A (or V)
    int32_t intVar = (scaled == scaled) ? (int32_t)fmaxf(-32768.0f, fminf(32767.0f, scaled)) : 0;
    while(*(array+1) && *(array+1) <= intVar){
        array += 2;
    }
    return (float)*array / 100.0;
} 
