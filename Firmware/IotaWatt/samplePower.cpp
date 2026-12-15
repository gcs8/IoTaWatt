#include <new>
#include "IotaWatt.h"
#include "adcBus.h"

static SampleResult measureVoltage(uint8_t channel, float calibration, float& volts);
static uint16_t pendingFaults;

// Coalesce even transient faults. Never write the SD message log in the
// sampling path or when another device is selected. Bit i means input i.
void reportSampleFaults(){
  static uint32_t last;
  uint32_t now = millis();
  if(IotaInputChannel::cappedAges && AdcBus::idle()){
    log("Bucket age capped at 1h: inputs mask 0x%04x", unsigned(IotaInputChannel::cappedAges));
    IotaInputChannel::cappedAges = 0;
  }
  if(pendingFaults && now && (!last || now - last >= 3600000u) && AdcBus::idle()){
    last = now;
    log("ADC fault: skipped inputs mask 0x%04x", unsigned(pendingFaults));
    pendingFaults = 0;
  }
}

static void skipSample(IotaInputChannel* input, SampleResult reason){
  // Only a good reading or known zero ends a hold. An interruption is
  // neither evidence of a rail/busy fault nor evidence of recovery.
  bool suspect = reason == BadBias || reason == SpiBusy;
  if(suspect && input->_holdCycles < 3) ++input->_holdCycles;
  if(reason == Interrupted || (suspect && input->_holdCycles < 3)){
    // Persistent half-cycle asymmetry can otherwise hold stale watts forever.
    constexpr uint8_t maxMisses = 128; // scheduled visits, not individual VT retries
    if(input->_missedVisits < maxMisses) ++input->_missedVisits;
    if(input->_missedVisits < maxMisses) return;
    // Don't overwrite a more specific ADC fault with a missing-cycle alarm.
    auto fault = input->_sampleFault;
    if(fault == BadAref || fault == BadBias || fault == SpiBusy) return;
    reason = NoValidCycle;
  }

  // Close the healthy interval before suppressing accrual through recovery.
  if(input->_sampleFault == SampleOK) input->ageBuckets(millis());
  if(reason == NoVoltage){
    if(input->_type == channelTypeVoltage){
      input->setHz(0);
      input->setVoltage(0);
    } else {
      input->setPower(0, 0);
      input->_reversed = false;
    }
    input->_sampleFault = NoVoltage;
    return; // switched-off VT, not an ADC fault
  }
  input->_sampleFault = reason;
  pendingFaults |= 1u << input->_channel;
  ++sampleSkips;
}
  
  /***************************************************************************************************
  *  samplePower()  Sample a channel.
  *  
  ****************************************************************************************************/
void samplePower(int channel, int overSample){
  trace(T_POWER,0,channel);
  if( ! inputChannel[channel]->isActive()){
    return;
  }
  
      // If it's a voltage channel, use voltage only sample, update and return.

  trace(T_POWER,0);
  if(inputChannel[channel]->_type == channelTypeVoltage){
    float VRMS;
    auto input = inputChannel[channel];
    SampleResult result = measureVoltage(channel, input->_calibration, VRMS);
    if(result != SampleOK) skipSample(input, result);
    else if(VRMS >= 0.0) input->setVoltage(VRMS);
    else skipSample(input, Interrupted); // no publishable voltage this visit
    return;
  }

         // Currently only voltage and power channels, so return if not one of those.
     
  if(inputChannel[channel]->_type != channelTypePower) return;

         // From here on, dealing with a power channel and associated voltage channel.

  trace(T_POWER,1);
  IotaInputChannel* Ichannel = inputChannel[channel];
  IotaInputChannel* Vchannel = inputChannel[Ichannel->_vchannel]; 
          
  byte Ichan = Ichannel->_channel;
  byte Vchan = Vchannel->_channel;
  
  double _Irms = 0;
  double _watts = 0;
  double _Vrms = 0;
  double _VA = 0;

  int16_t* IsamplePtr = Isample;
   
        // Invoke high speed sample collection.
        // If it fails, return.
 
  if(SampleResult rtc = sampleCycle(Vchannel, Ichannel)) {
    trace(T_POWER,2);
    skipSample(Ichannel, rtc);
    return;
  }          
      
        // Voltage calibration is the ratio of line voltage to voltage presented at the input.
        // Input voltage is further attenuated with voltage dividing resistors (Vadj_3).
        // So ratio of voltage at ADC vs line is calibration * Vadj_3.
    
  float Vref = getAref(Vchan);
  if(Vref <= 0) return skipSample(Ichannel, Vref < 0 ? SpiBusy : BadAref);
  double Vratio = Vchannel->_calibration * Vadj_3 * Vref / double(ADC_RANGE);

        // Compute Vrms from raw samples

  _Vrms = Vratio * sqrt((double)sumVsq / samples);
  
        // Iratio is straight Amps/ADC volt.
  
  float Iref = getAref(Ichan);
  if(Iref <= 0) return skipSample(Ichannel, Iref < 0 ? SpiBusy : BadAref);
  double Iratio = Ichannel->_calibration * Iref / double(ADC_RANGE);

        // Compute Irms from raw samples

  _Irms = Iratio * sqrt((double)sumIsq / samples);
  
      // Determine phase correction components.
      // stepCorrection is the number of V samples to add or subtract.
      // stepFraction is the interpolation to apply to the next V sample (0.0 - 1.0)
      // The phase correction is the net phase lead (+) of current computed as the 
      // (CT lead - VT lead) - any gross phase correction for 3 phase measurement.
      // Note that a reversed CT can be corrected by introducing a 180deg gross correction.

  float _phaseCorrection =  (Ichannel->getPhase(_Irms) - Vchannel->getPhase(_Vrms) - Ichannel->_vphase) * samples / 360.0;  // fractional Isamples correction
  int stepCorrection = int(_phaseCorrection);                                        // whole steps to correct 
  float stepFraction = _phaseCorrection - stepCorrection;                            // fractional step correction
  if(stepFraction < 0){                                                              // if current lead
    stepCorrection--;                                                                // One sample back
    stepFraction += 1.0;                                                             // and forward 1-fraction
  }
  Ichannel->_lastPhase = Ichannel->getPhase(_Irms) - Vchannel->getPhase(_Vrms);

  trace(T_POWER,3);

        // Recompute sums and squares with phase corrected samples.

  int16_t rawV;
  int16_t rawI;  
  // Products are integers. Sum exactly, then convert once: worst case
  // 999 * 2048^2 exceeds signed 32 bits but is exact in double.
  int64_t _sumVI = 0;
  int64_t _sumVsq = 0;
  // Phase correction changes only V. Reuse the exact current sum of
  // squares (<= 999 * 2048^2, fits uint32_t) and its RMS.
            
  Isample[samples] = Isample[0];
  Vsample[samples] = Vsample[0];      
  int Vindex = (samples + stepCorrection) % samples;
  for(int i=0; i<samples; i++){  
    rawI = *IsamplePtr;
    rawV = Vsample[Vindex]; 
    rawV += int(stepFraction * (Vsample[Vindex + 1] - Vsample[Vindex]));
    _sumVsq += rawV * rawV;
    _sumVI += rawV * rawI;      
    IsamplePtr++;
    if(++Vindex == samples) Vindex = 0;
  }

        // Compute Vrms, Irms, Power, etc.

  _Vrms = Vratio * sqrt((double)_sumVsq / samples);
  _watts = Vratio * Iratio * ((double)_sumVI / samples);
  _VA = _Vrms * _Irms;

  _watts *= Ichannel->_vmult;
  _VA *= Ichannel->_vmult;
  
        // If watts is negative and the channel is not explicitely signed, reverse it (backward CT).
        // If we do reverse it, and it's significant, mark it as such for reporting in the status API.

  Ichannel->_reversed = false;
  if( ! Ichannel->_signed){
    if(_watts < 0){
      _watts = -_watts;
      if(_watts > 5){
        Ichannel->_reversed = true;
      }
    }
  }
      // Update with the new power and voltage values.

  trace(T_POWER,5);
  Ichannel->setPower(_watts, _VA);
  trace(T_POWER,9);                                                                               
  return;
}

/****************************************************************************************************
 * sampleVoltage() is used to sample just voltage and is also used by the voltage calibration handler.
 * It uses sampleCycle specifying the voltage channel for both channel parameters thus 
 * doubling the number of voltage samples.
 * It returns the voltage corresponding to the supplied calibration factor
 ****************************************************************************************************/
float sampleVoltage(uint8_t Vchan, float Vcal){
  float volts;
  SampleResult result = measureVoltage(Vchan, Vcal, volts);
  if(result == NoVoltage) return 0;
  return result == SampleOK ? volts : -1.0f;
}

static SampleResult measureVoltage(uint8_t Vchan, float Vcal, float& volts){
  auto input = inputChannel[Vchan];
  int retries = 0;
  while(SampleResult rtc = sampleCycle(input, input)){
    if(rtc != Interrupted || retries++ > 3) return rtc;
  }
  float ref = getAref(Vchan);
  if(ref <= 0) return ref < 0 ? SpiBusy : BadAref;
  double Vratio = Vcal * Vadj_3 * ref / double(ADC_RANGE);
  // The integer division before sqrt is part of the existing calibration.
  volts = Vratio * sqrt((double)((sumVsq + sumIsq) / (samples * 2)));
  return SampleOK;
}
//**********************************************************************************************
//
//        getAref()  -  Get the current value of Aref
//
//**********************************************************************************************

static float reference(const AdcBus& bus, int channel){
  int value = bus.read(inputChannel[channel]->_aRef);
  if(value < 0) return -1; // SPI timeout, distinct from an invalid reference
  if(value == 0 || value == ADC_RANGE - 1) return 0;
  float volts = VrefVolts * ADC_RANGE / value;
  return volts >= 2.8f && volts <= 3.6f ? volts : 0;
}

float getAref(int channel){
  AdcBus bus;
  return bus ? reference(bus, channel) : -1;
}

//**********************************************************************************************
//
//        samplePhase()  -  Measure phase between two signals
//  
//        Returns:  Phase shift measured in degrees
//        Also:     IPri = Primary current measured
//                  ISec = CT Secondary current measured
//
//        Initializes by sampling for a few cycles to get the average Ichan ADC
//        value to be used as offset.  offset precision is increased by using a
//        14 bit value.  ADC readings are padded with two zeroes.
//
//        Once offset is determined, the main loop runs for a lot of cycles
//        to accumulate data for phase measurement, Irms, Crms etc.
//        These measurements are processed into double accumulators
//        As they are taken.  There is a circular buffer for "shift"
//        Isamples to do the sample shift.
//
//        In the end, the net shift is returned along with the adc voltages
//        of the Ichan and Cchan.
//
//**********************************************************************************************
float samplePhase(uint8_t Ichan, uint8_t Cchan, int shift){
  double VPri, VSec;
  return samplePhase(Ichan, Cchan, shift, &VPri, &VSec);
}

float samplePhase(uint8_t Ichan, uint8_t Cchan, int shift, double *VPri, double *VSec){

  int offsetCycles = 5;                            // Cycles sampled to determine offset value
  int cycles = 20;                                // Cycles sampled for phase calculation

  uint32_t dataMask = ((ADC_BITS + 6) << SPILMOSI) | ((ADC_BITS + 6) << SPILMISO);
  const uint32_t mask = ~((SPIMMOSI << SPILMOSI) | (SPIMMISO << SPILMISO));
  volatile uint8_t * fifoPtr8 = (volatile uint8_t *) &SPI1W0;

  IotaInputChannel* Ichannel = inputChannel[Ichan];
  IotaInputChannel* Cchannel = inputChannel[Cchan];

  byte ADC_IselectPin = ADC_selectPin[Ichannel->_addr >> 3];  // Chip select pin
  byte ADC_CselectPin = ADC_selectPin[Cchannel->_addr >> 3]; 
  
  uint32_t ADC_IselectMask = 1 << ADC_IselectPin;             // Mask for hardware chip select (pins 0-15)
  uint32_t ADC_CselectMask = 1 << ADC_CselectPin;
              
  uint8_t  Iport = inputChannel[Ichan]->_addr % 8;             // Port on ADC
  uint8_t  Cport = inputChannel[Cchan]->_addr % 8;         

  int16_t offsetI = 8192;       
  int16_t offsetC = 8192;
   
  int16_t rawI;                               // Raw ADC readings
  int16_t lastI;
  int16_t avgI;
  int16_t rawC;
  int16_t *isamples = new (std::nothrow) int16_t[shift+1];
  if( ! isamples) return 0;                   // B125: was written through unchecked
        
  int16_t crossLimit = cycles * 2 + 1;        // number of crossings in total
  int16_t crossCount = 0;                     // number of crossings encountered
  int16_t crossGuard = 5;                     // Guard against faux crossings (must be >= 2 initially)  

  uint32_t startMs = millis();                // Start of current half cycle
  uint32_t timeoutMs = 15;                    // Maximum time allowed per half cycle
  uint32_t firstCrossUs;                      // Time cycle at usec resolution for phase calculation
  uint32_t lastCrossUs;                       

  bool Ireverse = inputChannel[Ichan]->_reverse;
  bool Creverse = inputChannel[Cchan]->_reverse;

  double sumIsq = 0.0;
  double sumCsq = 0.0;
  double sumIC  = 0.0;
  int32_t sumI = 0;
  int32_t sumC = 0;
  int32_t samples = 0;

  AdcBus bus;
  int prime = bus ? bus.read(Ichannel->_addr) : -1;
  if(prime < 0){ delete[] isamples; return -998.0; }
  rawI = (prime << 2) - offsetI;
  samples = 0;

          // Sample to get offsets

  ESP.wdtFeed();                                     // Red meat for the silicon dog
  WDT_FEED();
  do{  
                      //*******************************
                      //* Sample the CT (C) channel   *
                      //*******************************
                                               
        GPOC = ADC_CselectMask;                            // digitalWrite(ADC_CselectPin, LOW); Select the ADC
        SPI1U1 = (SPI1U1 & mask) | dataMask;               // Set number of bits 
        SPI1W0 = (0x18 | Cport) << 3;                      // Data left aligned in low byte 
        SPI1CMD |= SPIBUSY;                                // Start the SPI clock 

          if(crossCount) {
            sumI += (rawI + lastI) >> 1;
            sumC += rawC;                                  // If past first crossing
            samples++;
          }
          lastI = rawI;
          crossGuard--;    
          
        if(!bus.finish(ADC_CselectMask)){ delete[] isamples; return -999.0; }
        rawC = (word(*fifoPtr8 & 0x01, *(fifoPtr8+1)) << 5) + ((*(fifoPtr8+2) & 0xE0) >> 3) - offsetC;
        if(Creverse) rawC = -rawC;

                      //************************************
                      //*  Sample the Current (I) channel  *
                      //************************************
         
        GPOC = ADC_IselectMask;                             // digitalWrite(ADC_IselectPin, LOW); Select the ADC
        SPI1U1 = (SPI1U1 & mask) | dataMask;
        SPI1W0 = (0x18 | Iport) << 3;
        SPI1CMD |= SPIBUSY;
               
          if((uint32_t)(millis()-startMs)>timeoutMs){                   // Something is wrong
            delete[] isamples;                               
            return -998.0;  
          }
        
        if(!bus.finish(ADC_IselectMask)){ delete[] isamples; return -999.0; }
        rawI = (word(*fifoPtr8 & 0x01, *(fifoPtr8+1)) << 5) + ((*(fifoPtr8+2) & 0xE0) >> 3) - offsetI;                           // digitalWrite(ADC_IselectPin, HIGH);  Deselect the ADC                       
        if(Ireverse) rawI = -rawI;

        // Finish up loop cycle by checking for zero crossing.
        // Crossing is defined by voltage changing signs  (Xor) and crossGuard negative.

        if(((rawI ^ lastI) & crossGuard) >> 15) {        // If crossed unambiguously (one but not both Vs negative and crossGuard negative 
          startMs = millis();                            // Reset the cycle clock 
          crossCount++;
          crossGuard = 10;                               // No more crosses for awhile                                    // Count the crossings 
          if(crossCount == 1){
            rawI = rawI >> 1;
            samples = 0;
          }
          else if(crossCount == offsetCycles) {
            rawI = rawI >> 1;
            sumI += (rawI + lastI) >> 1;
            sumC += rawC;                                  
            samples++;                       
            break;
          }
        }
  } while(true);

  ESP.wdtFeed();                                          // Red meat for the silicon dog
  WDT_FEED();

  offsetI += sumI / samples;
  offsetC = offsetI;
  prime = bus.read(Ichannel->_addr);
  if(prime < 0){ delete[] isamples; return -999.0; }
  rawI = (prime << 2) - offsetI;
  sumI = sumC = samples = 0;
  crossCount = 0;
  crossGuard = 10;

  do{  

                      //*******************************
                      //* Sample the CT (C) channel   *
                      //*******************************
                                               
        GPOC = ADC_CselectMask;                            // digitalWrite(ADC_CselectPin, LOW); Select the ADC
        SPI1U1 = (SPI1U1 & mask) | dataMask;               // Set number of bits 
        SPI1W0 = (0x18 | Cport) << 3;                      // Data left aligned in low byte 
        SPI1CMD |= SPIBUSY;                                // Start the SPI clock 

              // Do some loop housekeeping asynchronously while SPI runs.

          if(crossCount) {                                  // If past first crossing
            avgI = (rawI + lastI) >> 1;
            int32_t I = avgI;
            if(shift){
              int Indx = samples % shift;
              I = isamples[Indx];
              isamples[Indx] = avgI;
            } 
            if(samples >= shift){
              sumI += I;
              sumC += rawC;
              sumCsq += rawC * rawC;
              sumIsq += I * I;
              sumIC += I * rawC;
            }
            samples++;
          }
          lastI = rawI;
          crossGuard--;    
          
              // Now wait for SPI to complete
        
        if(!bus.finish(ADC_CselectMask)){ delete[] isamples; return -999.0; }
        rawC = (word(*fifoPtr8 & 0x01, *(fifoPtr8+1)) << 5) + ((*(fifoPtr8+2) & 0xE0) >> 3) - offsetC;
        if(Creverse) rawC = -rawC;

                      //************************************
                      //*  Sample the Current (I) channel  *
                      //************************************
         
        GPOC = ADC_IselectMask;                             // digitalWrite(ADC_IselectPin, LOW); Select the ADC
        SPI1U1 = (SPI1U1 & mask) | dataMask;
        SPI1W0 = (0x18 | Iport) << 3;
        SPI1CMD |= SPIBUSY;
        
              // Do some housekeeping asynchronously while SPI runs.
              // Check for timeout.  The clock gets reset at each crossing, so the
              // timeout value is a little more than a half cycle - 10ms @ 60Hz, 12ms @ 50Hz.
              // The most common cause of timeout here is unplugging the AC reference VT.  Since the
              // deICce is typically sampling 60% of the time, there is a high probability this
              // will happen if the adapter is unplugged.
              // So handling needs to be robust.
        
          if((uint32_t)(millis()-startMs)>timeoutMs){                   // Something is wrong
            delete[] isamples;                               
            return -999.0;                                                // Return a failure
          }
                              
              // Now wait for SPI to complete
        
        if(!bus.finish(ADC_IselectMask)){ delete[] isamples; return -999.0; }
        rawI = (word(*fifoPtr8 & 0x01, *(fifoPtr8+1)) << 5) + ((*(fifoPtr8+2) & 0xE0) >> 3) - offsetI;                           // digitalWrite(ADC_IselectPin, HIGH);  Deselect the ADC                       
        if(Ireverse) rawI = -rawI;

        // Finish up loop cycle by checking for zero crossing.
        // Crossing is defined by voltage changing signs  (Xor) and crossGuard negative.

        if(((rawI ^ lastI) & crossGuard) >> 15) {        // If crossed unambiguously (one but not both Vs negative and crossGuard negative 
          startMs = millis();                            // Reset the cycle clock 
          crossCount++;                                  // Count the crossings 
          crossGuard = 40;                               // No more crosses for awhile                                    
          if(crossCount == 1){
            rawI = rawI >> 1;
            samples = 0;
            firstCrossUs = micros();
          }
          else if(crossCount == crossLimit) {
            rawI = rawI >> 1;
            lastCrossUs = micros();                      // To compute frequency
            crossGuard = shift + 1;                      // Finish sampling shifted I
          }
        }
  } while(crossCount < crossLimit || crossGuard > 0);
  
  delete[] isamples;
  samples -= (shift + 1);
  double Irms = sqrt(sumIsq / samples); 
  double Crms = sqrt(sumCsq / samples);
  double IC = sumIC / samples;
  float  phaseDiff = ((double)57.29578 * acos(IC / (Irms * Crms))) - 0.040;
  double shiftDeg = (double)shift * (360.0 * (float)cycles) / (float)samples;
  float primary = reference(bus, Ichan);
  if(primary <= 0) return -999.0;
  float secondary = reference(bus, Cchan);
  if(secondary <= 0) return -999.0;
  *VPri = Irms * primary / 16384.0;
  *VSec = Crms * secondary / 16384.0;

  return phaseDiff-shiftDeg; 
} 