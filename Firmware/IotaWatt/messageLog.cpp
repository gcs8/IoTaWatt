#include "IotaWatt.h"
#include "messageFile.h"

void messageLog::flushBuffer(){
    Serial.write(buf, bufPos);
    if(hasSD) MessageFile::append(buf, bufPos);
    bufPos = 0;
}

void messageLog::endMsg(){
    println();
    flushBuffer();
    newMsg = true;
}

size_t messageLog::write(uint8_t byte){
    if(newMsg){
        newMsg = false;
        if(restart){
            restart = false;
            print(F("\r\n** Restart **\r\n\n"));
        }
        if(timeValid){
            print(datef(localTime(), "M/DD/YY hh:mm:ss"));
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
