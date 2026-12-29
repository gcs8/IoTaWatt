#ifndef Emoncms_uploader_h
#define Emoncms_uploader_h

#ifdef IOTAWATT_HOST_TEST
#include "host_uploader_deps.h"         // host unit tests (Firmware/test/shim)
#else
#include "IotaWatt.h"
#endif
#include "Uploader.h"
#include "emoncmsResume.h"

//extern uint32_t emoncms_dispatch(struct serviceBlock *serviceBlock);
extern Uploader*emoncms;

class Emoncms_uploader : public Uploader
{
    public:
        Emoncms_uploader() :_node(0),
                            _userID(0),
                            _sha256(0),
                            _base64Sha(0),
                            _revision(0),
                            _encrypt(false),
                            _encrypted(false)
        {
            _id = charstar("Emoncms");
        };

        ~Emoncms_uploader(){
            
            delete[] _id;
            delete[] _node;
            delete[] _userID;
            delete[] _base64Sha;
            delete[] _sha256;                       // were leaked each time the uploader ended
            delete _outputs;
            emoncms = nullptr;
        };

        bool configCB(const char *JsonText);
        //uint32_t dispatch(struct serviceBlock *serviceBlock);

        uint32_t positionTarget();          // hash of server, node, userid for the saved position (S24)
    protected:
        char *_node;
        char *_userID;
        uint8_t *_sha256;
        char *_base64Sha;
        uint8_t _cryptoKey[16]{};
        int _revision;
        bool _encrypt;
        uint32_t _postBase = 0;                 // base for this bulk's signed offsets
        uint32_t _lastSaved = 0;                // last position saved to the SD card (encrypted mode)
        uint32_t _cursorTarget = 0;             // positionTarget() that _lastSent belongs to
        bool _encrypted;
        uint8_t _cursorFailures = 0;
        bool resumeAt(uint32_t cursor);
        uint32_t invalidCursor();
        EmoncmsResumeScan _resumeScan;          // the query reply, read as it arrives (P0-6)

        void     checkpoint() override;
        void     queryLast();
        uint32_t handle_query_s();
        uint32_t handle_checkQuery_s();
        uint32_t handle_write_s();
        uint32_t handle_checkWrite_s();
        bool     configCB(JsonObject &);

        void     setRequestHeaders();
        void     setResponseReader();
        void     readQuery();
        int      scriptCompare(Script *a, Script *b);
};

#endif