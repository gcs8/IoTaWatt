#pragma once
#include <Arduino.h>

class messageLog: public Print {

    public:

        messageLog() = default;

        size_t      write(const uint8_t);
        size_t      write(const uint8_t*, const size_t);
        void        endMsg();

    protected:

        void flushBuffer(bool final = false);
        uint32_t owner = 0;
        uint8_t prefix = 0;
        uint8_t buf[48];
        uint8_t bufPos = 0;
        bool flushing = false;
        bool newMsg = true;
        bool restart = true;
};

extern messageLog Message_log;

// One statement (safe as the body of an unbraced if). The dead printf() lets the compiler check the
// format against its arguments (-Wformat), which it can't through PSTR(); it generates no code.
#define log(format,...)  do { if(0) printf((format),##__VA_ARGS__); \
                              Message_log.printf_P(PSTR(format),##__VA_ARGS__); Message_log.endMsg(); } while(0)
