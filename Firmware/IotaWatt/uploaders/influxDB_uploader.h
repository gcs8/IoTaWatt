#ifndef influxDB_uploader_h
#define influxDB_uploader_h

#ifdef IOTAWATT_HOST_TEST
#include "host_uploader_deps.h"         // host unit tests (Firmware/test/shim)
#else
#include "IotaWatt.h"
#endif
#include "influxBase.h"

extern uint32_t influxDB_v1_dispatch(struct serviceBlock *serviceBlock);
extern Uploader* influxDB_v1;

class influxDB_uploader : public influxBase
{
    public:
        influxDB_uploader():
            influxBase(T_influx1),
            _user(0),
            _pwd(0),
            _retention(0),
            _database(0)
        {
            _id = charstar("influxDB");
        };

        ~influxDB_uploader(){
            delete[] _retention;
            delete[] _database;
            delete[] _user;
            delete[] _pwd;
            delete[] _id;
            delete _outputs;
            influxDB_v1 = nullptr;
        };

        bool configCB(const char *JsonText);
        uint32_t dispatch(struct serviceBlock *serviceBlock);

    private:

        char *_user;
        char *_pwd;
        char *_retention;
        char *_database;
        uint32_t _futurePoint = 0;

        void queryLast();
        uint32_t handle_query_s();
        uint32_t handle_checkQuery_s();
        String writeEndpoint();
        bool configCB(JsonObject &);

        void setRequestHeaders();
        int scriptCompare(Script *a, Script *b);
};

#endif
