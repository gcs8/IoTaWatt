#ifndef influxBase_h
#define influxBase_h

#ifdef IOTAWATT_HOST_TEST
#include "host_uploader_deps.h"         // host unit tests (Firmware/test/shim)
#else
#include "IotaWatt.h"
#endif
#include "Uploader.h"

/*****************************************************************************************
 *  influxBase: what the InfluxDB v1 (influxDB_uploader) and v2 (influxDB2_uploader)
 *  uploaders have in common. Both post the same line protocol built from the same
 *  configuration ("measurement", "fieldkey", "tagset", "heap", "stop"); they differ in the
 *  write endpoint, the query for the last entry, and authentication.
 * **************************************************************************************/

class influxBase : public Uploader
{
    public:
        influxBase(uint8_t traceModule)
            :_tagSet(nullptr)
            ,_measurement(nullptr)
            ,_fieldKey(nullptr)
            ,_writeEndpoint(nullptr)
            ,_rowBuf(nullptr)
            ,_heap(false)
            ,_traceModule(traceModule)
            {}

        bool config(const char*) override;
        virtual ~influxBase(){
            delete[] _measurement;
            delete[] _fieldKey;
            delete[] _writeEndpoint;
            delete[] _rowBuf;
            delete _tagSet;
        }

    protected:

        struct influxTag {
            influxTag* next;
            char*      key;
            char*      value;
            influxTag()
                :next(nullptr)
                ,key(nullptr)
                ,value(nullptr)
                {}
            ~influxTag(){
                delete[] key;
                delete[] value;
                delete   next;
            }
        } *_tagSet;

        char *_measurement;
        char *_fieldKey;
        char *_writeEndpoint;
        char *_rowBuf;
        uint32_t _skipKey = 0, _postKey = 0, _isolateThrough = 0;
        unsigned _skip = 0, _postSkip = 0;
        uint8_t _failures = 0, _bad = 0;
        uint32_t _badKey = 0;
        unsigned _badField = 0, _postField = 0;
        // A sorted output index identifies its expanded measurement, tags and field
        // for this configuration. Never evict a known reject to chase another.
        struct Rejected { unsigned field; uint32_t retry; } _rejected[8]{}, _heapReject{};
        Rejected* _probe = nullptr;
        bool _sentHeap = false;
        Rejected* rejected(unsigned field);
        uint32_t probe(Rejected& bad, const char* line, size_t len);
        void discardRequest();
        uint32_t retryBuild();
        uint32_t backoff(unsigned first = 10);
        uint32_t transportRetry() override;
        size_t formatPoint(char* dst, size_t cap, Script* script, double value, uint32_t key, bool heap);
        bool point(String&, Script*, double, uint32_t, bool);
        uint32_t handle_checkWrite_s() override;
        bool _heap;
        void replayPartial();
        const uint8_t _traceModule;                         // T_influx1 or T_influx2

        uint32_t handle_write_s();                          // build the line protocol and post it
        const char* writeEndpoint() const { return _writeEndpoint ? _writeEndpoint : ""; }
        bool configLineProtocol(JsonObject& config);        // the shared settings; sorts the outputs
        String varStr(const char *in, Script *script);      // $device, $name, $units substituted
};

#endif
