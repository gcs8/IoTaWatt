#include "IotaWatt.h"
#include "messageFile.h"
#include "remoteLog.h"
#ifdef IOTAWATT_LAB
#include "lab.h"
#endif

void messageLog::flushBuffer(bool final){
    flushing = true;
    size_t length = bufPos;
    bufPos = 0;
    RemoteLog::sender.append(buf+prefix, length-prefix, final);
    prefix = 0;
    Serial.write(buf, length);
    // A CID diagnostic must not issue another CMD10. Private mount work
    // must not trigger a message scan or flush a sector to a candidate.
    if(SdMedia::quiet || SdMedia::blocked){ flushing = false; return; }
#ifdef IOTAWATT_LAB
    // A failed early append leaves SdFat's shared cache dirty. Preserve
    // boot reads of credentials/config so the admin can clear the fault.
    if(hasSD && SdMedia::current(owner) && !Lab::readOnly()) MessageFile::append(buf, length);
#else
    if(hasSD && SdMedia::current(owner)) MessageFile::append(buf, length);
#endif
    flushing = false;
}

void messageLog::endMsg(){
    println();
    if(flushing) return;
    flushBuffer(true);
    newMsg = true;
}

size_t messageLog::write(uint8_t byte){
    if(flushing) return Serial.write(byte);
    if(newMsg){
        newMsg = false;
        owner = SdMedia::generation;
        if(restart){
            restart = false;
            print(F("\r\n** Restart **\r\n\n"));
        }
        if(timeValid){
            char fmt[18];
            strcpy_P(fmt, PSTR("M/DD/YY hh:mm:ss"));
            print(datef(localTime(), fmt));
            if(!localTimeDiff) write('z');
            write(' ');
        }
        prefix = bufPos; // exclude local banner and timestamp from RFC 5424 MSG
    }
    if(bufPos == sizeof buf) flushBuffer();
    buf[bufPos++] = byte;
    return 1;
}

size_t messageLog::write(const uint8_t* data, size_t len){
    for(size_t i=0; i<len; ++i) write(data[i]);
    return len;
}
