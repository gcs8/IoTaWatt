#include "IotaWatt.h"
#include "messageFile.h"

void messageLog::flushBuffer(){
    flushing = true;
    size_t length = bufPos;
    bufPos = 0;
    Serial.write(buf, length);
    if(hasSD) MessageFile::append(buf, length);
    flushing = false;
}

void messageLog::endMsg(){
    println();
    if(flushing) return;
    flushBuffer();
    newMsg = true;
}

size_t messageLog::write(uint8_t byte){
    if(flushing) return Serial.write(byte);
    if(newMsg){
        newMsg = false;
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
    }
    if(bufPos == sizeof buf) flushBuffer();
    buf[bufPos++] = byte;
    return 1;
}

size_t messageLog::write(const uint8_t* data, size_t len){
    for(size_t i=0; i<len; ++i) write(data[i]);
    return len;
}
