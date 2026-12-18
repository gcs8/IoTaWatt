#pragma once
constexpr int pin_I2C_SDA=4, pin_I2C_SCL=5, INPUT_PULLUP=2, OUTPUT_OPEN_DRAIN=3, LOW=0, HIGH=1;
static void pinMode(int,int){}
static void digitalWrite(int,int){}
static int digitalRead(int){ return 1; }
static void delayMicroseconds(unsigned){}

// Capture the real lwIP callback registrations. Nothing advances until the test drives it.
using ip_addr_t = uint32_t;
constexpr int SNTP_MAX_SERVERS=1, ERR_OK=0, ERR_INPROGRESS=-5, PBUF_RAM=0, PBUF_TRANSPORT=0;
static ip_addr_t dhcpServer;
static const ip_addr_t* sntp_getserver(int){ return &dhcpServer; }
#define IP_IS_V4(p) true
#define ip4_addr_get_u32(p) (*(p))
#define ip_2_ip4(p) (p)
#define ip_addr_cmp(a,b) (*(a)==*(b))
static void (*dns)(const char*, const ip_addr_t*, void*);
static void* cookie;
static int dns_gethostbyname(const char*, ip_addr_t*, decltype(dns) cb, void* arg){
  dns = cb; cookie = arg; return ERR_INPROGRESS;
}
struct udp_pcb {} pcb;
struct pbuf { uint8_t data[48]; } packet;
static void (*onPacket)(void*, udp_pcb*, pbuf*, const ip_addr_t*, uint16_t);
static udp_pcb* udp_new(){ return &pcb; }
static int udp_connect(udp_pcb*, ip_addr_t*, int){ return 0; }
static pbuf* pbuf_alloc(int,int,int){ return &packet; }
static int pbuf_take(pbuf* p, void* data, int n){ memcpy(p->data,data,n); return 0; }
static int pbuf_copy_partial(pbuf* p, void* dst, int n, int){ memcpy(dst,p->data,n); return n; }
static void pbuf_free(pbuf*){}
static void udp_recv(udp_pcb*, decltype(onPacket) cb, void*){ onPacket=cb; }
static int udp_send(udp_pcb*, pbuf*){ return 0; }
static void udp_remove(udp_pcb*){ onPacket=nullptr; }
