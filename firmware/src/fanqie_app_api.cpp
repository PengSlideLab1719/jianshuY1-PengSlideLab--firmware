// GNU GPL-3.0-only derived implementation of the Fanqie reading protocol.
// Protocol/signing logic adapted from fanqie.koplugin by hesan1232 and the moon contributors.
#include "fanqie_app_api.h"
#include "online_tls.h"
#include <ArduinoJson.h>
#include <WiFi.h>
#include <HTTPClient.h>
#include <esp_heap_caps.h>
#include <esp_system.h>
#include <mbedtls/aes.h>
#include <mbedtls/md.h>
#include "fanqie_body.h"
#include <algorithm>
#include <array>
#include <ctime>
#include <cstring>
#include <cstdlib>
#include <iterator>
#include <string>
#include <vector>
#include <utility>

namespace fqapp {
namespace {
constexpr char ApiHost[] = "https://api5-normal-sinfonlinec.fqnovel.com";
constexpr char RegisterHost[] = "https://log.snssdk.com";
constexpr char HardcodedKeyHex[] = "ac25c67ddd8f38c1b37a2348828e222e";
constexpr char SignKeyHex[] = "ac1adaae95a7af94a5114ab3b3a97dd80050aa0a39314c40528caec95256c28c";
constexpr uint32_t Aid = 1967, LadonAid = 3019, LicenseId = 1611921764;
constexpr uint32_t SdkVersion = 134744640;
constexpr char SdkVersionString[] = "v04.04.05-ov-android";
constexpr char VersionCode[] = "73733";
constexpr char VersionName[] = "7.3.7.33";
constexpr char DeviceType[] = "P30";
constexpr char DeviceBrand[] = "HUAWEI";
constexpr char OsVersion[] = "12";
constexpr char OsApi[] = "31";
constexpr char Channel[] = "43536163a";
constexpr char Resolution[] = "1280*720";
constexpr char Dpi[] = "240";
constexpr char Abi[] = "arm64-v8a";
constexpr char RomVersion[] = "S643.217451.03386707";
constexpr char DidKey[] = "fqAppDid";
constexpr char IidKey[] = "fqAppIid";
constexpr char CdidKey[] = "fqAppCdid";
constexpr char OpenKey[] = "fqAppOpen";
constexpr char ClientKey[] = "fqAppClient";
constexpr char ContentKey[] = "fqV1Key";
constexpr char ContentKeyDevice[] = "fqKeyDid";
constexpr char ContentKeyTime[] = "fqKeyTime";

class AppJsonMemory final : public ArduinoJson::Allocator {
public:
    void* allocate(size_t n) override { return heap_caps_malloc(n, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT); }
    void deallocate(void* p) override { heap_caps_free(p); }
    void* reallocate(void* p, size_t n) override { return heap_caps_realloc(p,n,MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT); }
};

using Bytes = std::vector<uint8_t>;

void randomBytes(uint8_t* out, size_t n) {
    for (size_t i = 0; i < n; i += 4) {
        const uint32_t r = esp_random();
        const size_t count = std::min<size_t>(4, n - i);
        for (size_t j = 0; j < count; ++j) out[i + j] = uint8_t(r >> (j * 8));
    }
}

std::string hex(const uint8_t* data, size_t size, bool upper = false) {
    const char* digits = upper ? "0123456789ABCDEF" : "0123456789abcdef";
    std::string out(size * 2, '0');
    for (size_t i = 0; i < size; ++i) {
        out[i * 2] = digits[data[i] >> 4];
        out[i * 2 + 1] = digits[data[i] & 15];
    }
    return out;
}

bool unhex(const std::string& text, Bytes& out) {
    if (text.size() % 2) return false;
    auto nibble = [](char c) -> int {
        if (c >= '0' && c <= '9') return c - '0';
        if (c >= 'a' && c <= 'f') return c - 'a' + 10;
        if (c >= 'A' && c <= 'F') return c - 'A' + 10;
        return -1;
    };
    out.resize(text.size() / 2);
    for (size_t i = 0; i < out.size(); ++i) {
        const int hi = nibble(text[i * 2]), lo = nibble(text[i * 2 + 1]);
        if (hi < 0 || lo < 0) return false;
        out[i] = uint8_t((hi << 4) | lo);
    }
    return true;
}

std::string base64Encode(const uint8_t* data, size_t size) {
    static constexpr char table[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    std::string out;
    out.reserve(((size + 2) / 3) * 4);
    for (size_t i = 0; i < size; i += 3) {
        const uint32_t a = data[i];
        const uint32_t b = i + 1 < size ? data[i + 1] : 0;
        const uint32_t c = i + 2 < size ? data[i + 2] : 0;
        const uint32_t v = (a << 16) | (b << 8) | c;
        out += table[(v >> 18) & 63]; out += table[(v >> 12) & 63];
        out += i + 1 < size ? table[(v >> 6) & 63] : '=';
        out += i + 2 < size ? table[v & 63] : '=';
    }
    return out;
}

bool base64Decode(const std::string& text, Bytes& out) {
    static constexpr char table[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    int value = 0, bits = -8;
    out.clear(); out.reserve(text.size() * 3 / 4);
    for (char c : text) {
        if (c == '=') break;
        if (c == '-' ) c = '+'; else if (c == '_') c = '/';
        const char* p = std::strchr(table, c);
        if (!p) continue;
        value = (value << 6) | int(p - table);
        bits += 6;
        if (bits >= 0) { out.push_back(uint8_t(value >> bits)); bits -= 8; }
    }
    return !out.empty();
}

bool md5(const uint8_t* data, size_t size, std::array<uint8_t, 16>& out) {
    const auto* info = mbedtls_md_info_from_type(MBEDTLS_MD_MD5);
    return info && mbedtls_md(info, data, size, out.data()) == 0;
}

bool aesCbc(const Bytes& input, const Bytes& key, const uint8_t* iv, bool encrypt, Bytes& output) {
    if (input.empty() || input.size() % 16 || (key.size() != 16 && key.size() != 24 && key.size() != 32)) return false;
    mbedtls_aes_context aes;
    mbedtls_aes_init(&aes);
    int rc = encrypt ? mbedtls_aes_setkey_enc(&aes, key.data(), unsigned(key.size() * 8)) :
                       mbedtls_aes_setkey_dec(&aes, key.data(), unsigned(key.size() * 8));
    output = input;
    std::array<uint8_t, 16> ivCopy;
    std::copy_n(iv, 16, ivCopy.begin());
    if (!rc) rc = mbedtls_aes_crypt_cbc(&aes, encrypt ? MBEDTLS_AES_ENCRYPT : MBEDTLS_AES_DECRYPT,
                                        output.size(), ivCopy.data(), output.data(), output.data());
    mbedtls_aes_free(&aes);
    return rc == 0;
}

Bytes pkcs7(const Bytes& data) {
    Bytes out = data;
    const uint8_t pad = uint8_t(16 - (out.size() % 16));
    out.insert(out.end(), pad, pad);
    return out;
}

bool unpad(Bytes& data) {
    if (data.empty()) return false;
    const uint8_t n = data.back();
    if (!n || n > 16 || n > data.size()) return false;
    for (size_t i = data.size() - n; i < data.size(); ++i) if (data[i] != n) return false;
    data.resize(data.size() - n);
    return true;
}

bool aesCbcPadded(const Bytes& input, const Bytes& key, const uint8_t* iv, bool encrypt, Bytes& output) {
    if (encrypt) output = pkcs7(input);
    else output = input;
    if (!aesCbc(output, key, iv, encrypt, output)) return false;
    return encrypt || unpad(output);
}

uint32_t rol32(uint32_t x, unsigned n) { n &= 31; return n ? (x << n) | (x >> (32 - n)) : x; }
uint64_t rol64(uint64_t x, unsigned n) { n &= 63; return n ? (x << n) | (x >> (64 - n)) : x; }
uint64_t ror64(uint64_t x, unsigned n) { n &= 63; return n ? (x >> n) | (x << (64 - n)) : x; }
uint64_t readLe64(const uint8_t* p) {
    uint64_t v = 0; for (unsigned i = 0; i < 8; ++i) v |= uint64_t(p[i]) << (i * 8); return v;
}
void writeLe64(uint8_t* p, uint64_t v) { for (unsigned i = 0; i < 8; ++i) p[i] = uint8_t(v >> (i * 8)); }
void writeBe32(uint8_t* p, uint32_t v) { p[0]=uint8_t(v>>24);p[1]=uint8_t(v>>16);p[2]=uint8_t(v>>8);p[3]=uint8_t(v); }
uint32_t readBe32(const uint8_t* p) { return (uint32_t(p[0])<<24)|(uint32_t(p[1])<<16)|(uint32_t(p[2])<<8)|p[3]; }

std::array<uint8_t, 32> sm3(const uint8_t* source, size_t size) {
    static constexpr uint32_t initial[8] = {0x7380166f,0x4914b2b9,0x172442d7,0xda8a0600,0xa96f30bc,0x163138aa,0xe38dee4d,0xb0fb0e4e};
    std::array<uint32_t,8> state; std::copy(std::begin(initial),std::end(initial),state.begin());
    Bytes message(source, source + size); const uint64_t bitLen = uint64_t(size) * 8;
    message.push_back(0x80); while (message.size() % 64 != 56) message.push_back(0);
    uint8_t lenBytes[8]; for (unsigned i=0;i<8;++i) lenBytes[7-i]=uint8_t(bitLen>>(i*8));
    message.insert(message.end(),lenBytes,lenBytes+8);
    auto p0=[](uint32_t x){return x^rol32(x,9)^rol32(x,17);};
    auto p1=[](uint32_t x){return x^rol32(x,15)^rol32(x,23);};
    for(size_t off=0;off<message.size();off+=64){
        uint32_t w[68],w1[64]; for(unsigned i=0;i<16;++i) w[i]=readBe32(message.data()+off+i*4);
        for(unsigned j=16;j<68;++j) w[j]=p1(w[j-16]^w[j-9]^rol32(w[j-3],15))^rol32(w[j-13],7)^w[j-6];
        for(unsigned j=0;j<64;++j) w1[j]=w[j]^w[j+4];
        uint32_t a=state[0],b=state[1],c=state[2],d=state[3],e=state[4],f=state[5],g=state[6],h=state[7];
        for(unsigned j=0;j<64;++j){
            const uint32_t tj=j<16?0x79cc4519:0x7a879d8a;
            const uint32_t ff=j<16?(a^b^c):((a&b)|(a&c)|(b&c));
            const uint32_t gg=j<16?(e^f^g):((e&f)|(~e&g));
            const uint32_t ss1=rol32(rol32(a,12)+e+rol32(tj,j),7),ss2=ss1^rol32(a,12);
            const uint32_t tt1=ff+d+ss2+w1[j],tt2=gg+h+ss1+w[j];
            d=c;c=rol32(b,9);b=a;a=tt1;h=g;g=rol32(f,19);f=e;e=p0(tt2);
        }
        state[0]^=a;state[1]^=b;state[2]^=c;state[3]^=d;state[4]^=e;state[5]^=f;state[6]^=g;state[7]^=h;
    }
    std::array<uint8_t,32> out{}; for(unsigned i=0;i<8;++i) writeBe32(out.data()+i*4,state[i]); return out;
}

void pbVarint(Bytes& out, uint64_t v) { while(v>=0x80){out.push_back(uint8_t(v)|0x80);v>>=7;}out.push_back(uint8_t(v)); }
void pbField(Bytes& out, uint32_t index, uint32_t wire, const Bytes& payload) { pbVarint(out,(index<<3)|wire);out.insert(out.end(),payload.begin(),payload.end()); }
void pbInt(Bytes& out,uint32_t index,uint64_t v){Bytes p;pbVarint(p,v);pbField(out,index,0,p);}
void pbBytes(Bytes& out,uint32_t index,const uint8_t* data,size_t size){Bytes p;pbVarint(p,size);p.insert(p.end(),data,data+size);pbField(out,index,2,p);}
void pbString(Bytes& out,uint32_t index,const std::string& s){pbBytes(out,index,reinterpret_cast<const uint8_t*>(s.data()),s.size());}

std::array<uint8_t,32> signKey() { Bytes v; unhex(SignKeyHex,v); std::array<uint8_t,32> out{}; if(v.size()==out.size()) std::copy(v.begin(),v.end(),out.begin()); return out; }
std::array<uint8_t,32> innerSimonKey() {
    const auto key=signKey(); static constexpr uint8_t salt[]={0xf2,0x81,0x61,0x6f};
    Bytes input(key.begin(),key.end());input.insert(input.end(),std::begin(salt),std::end(salt));input.insert(input.end(),key.begin(),key.end());return sm3(input.data(),input.size());
}

void makeSimonKeys(const uint8_t* key, std::array<uint64_t,72>& round) {
    for(unsigned i=0;i<4;++i) round[i]=readLe64(key+i*8);
    constexpr uint64_t z=0x3dc94c3a046d678bULL;
    for(unsigned i=4;i<72;++i){uint64_t tmp=ror64(round[i-1],3)^round[i-3];tmp^=ror64(tmp,1);const uint64_t bit=(z>>((i-4)%62))&1;round[i]=~round[i-4]^tmp^bit^3;}
}
void simonEncrypt(const uint8_t* input,uint8_t* output,const std::array<uint64_t,72>& keys){
    uint64_t x=readLe64(input),y=readLe64(input+8);
    for(unsigned i=0;i<72;++i){const uint64_t f=(rol64(y,1)&rol64(y,8))^rol64(y,2);const uint64_t oldX=x;x=y;y=oldX^f^keys[i];}
    writeLe64(output,x);writeLe64(output+8,y);
}
void simonEcb(const Bytes& input,const std::array<uint8_t,32>& key,Bytes& output){
    std::array<uint64_t,72> round{};makeSimonKeys(key.data(),round);output.resize(input.size());
    for(size_t i=0;i<input.size();i+=16)simonEncrypt(input.data()+i,output.data()+i,round);
}

uint64_t decimalU64(const String& text) { return strtoull(text.c_str(),nullptr,10); }

std::string makeLadon(uint32_t seconds) {
    uint8_t random[4];randomBytes(random,sizeof(random));
    const std::string randomBytesText(reinterpret_cast<char*>(random),4);
    const std::string seed=randomBytesText+std::to_string(Aid);
    std::array<uint8_t,16> digest{}; if(!md5(reinterpret_cast<const uint8_t*>(seed.data()),seed.size(),digest)) return {};
    const std::string digestHex=hex(digest.data(),digest.size());
    std::array<uint8_t,288> table{};std::memcpy(table.data(),digestHex.data(),32);
    uint64_t b0=readLe64(table.data()),b8=readLe64(table.data()+8);
    uint64_t q0=readLe64(table.data()+16),q1=readLe64(table.data()+24);
    for(unsigned i=0;i<34;++i){
        uint64_t x=ror64(b8,8)+b0;x^=i;
        const uint64_t queued=x;
        const uint64_t next=x^ror64(b0,61);
        writeLe64(table.data()+(i+1)*8,next);
        b0=next;b8=q0;q0=q1;q1=queued;
    }
    std::array<uint64_t,34> schedule{};
    for(unsigned i=0;i<schedule.size();++i)schedule[i]=readLe64(table.data()+i*8);
    std::string data=std::to_string(seconds)+"-"+std::to_string(LicenseId)+"-"+std::to_string(LadonAid);
    Bytes padded(data.begin(),data.end());padded=pkcs7(padded);Bytes cipher(padded.size());
    for(size_t off=0;off<padded.size();off+=16){uint64_t x=readLe64(padded.data()+off),y=readLe64(padded.data()+off+8);for(unsigned i=0;i<34;++i){y=schedule[i]^(x+ror64(y,8));x=y^ror64(x,61);}writeLe64(cipher.data()+off,x);writeLe64(cipher.data()+off+8,y);}
    Bytes output(random,random+4);output.insert(output.end(),cipher.begin(),cipher.end());return base64Encode(output.data(),output.size());
}

std::string makeArgus(const std::string& query,uint32_t seconds,const String& deviceId,uint32_t randomValue){
    const auto key=signKey();const std::string did=deviceId.c_str();
    Bytes pb;pbInt(pb,1,uint32_t(0x20200929u<<1));pbInt(pb,2,2);pbInt(pb,3,randomValue);pbString(pb,4,"1967");pbString(pb,5,did);pbString(pb,6,std::to_string(LicenseId));pbString(pb,7,VersionName);pbString(pb,8,SdkVersionString);pbInt(pb,9,SdkVersion);
    const uint8_t zero8[8]={};pbBytes(pb,10,zero8,8);pbInt(pb,11,0);pbInt(pb,12,uint32_t(seconds<<1));
    const uint8_t zero16[16]={};auto bh=sm3(zero16,sizeof(zero16));pbBytes(pb,13,bh.data(),6);auto qh=sm3(reinterpret_cast<const uint8_t*>(query.data()),query.size());pbBytes(pb,14,qh.data(),6);pbInt(pb,20,738);
    Bytes sub;pbString(sub,1,DeviceType);pbString(sub,2,OsVersion);pbString(sub,3,"googleplay");pbInt(sub,4,0x48000000);pbBytes(pb,23,sub.data(),sub.size());
    Bytes padded=pkcs7(pb),inner;const auto simonKey=innerSimonKey();simonEcb(padded,simonKey,inner);
    Bytes mixed={0xf2,0xf7,0xfc,0xff,0xf2,0xf7,0xfc,0xff};mixed.insert(mixed.end(),inner.begin(),inner.end());
    for(size_t i=8;i<mixed.size();++i)mixed[i]^=mixed[(i-8)%8];std::reverse(mixed.begin(),mixed.end());
    Bytes wrapped={0xa6,0x6e,0xad,0x9f,0x77,0x01,0xd0,0x0c,0x18};wrapped.insert(wrapped.end(),mixed.begin(),mixed.end());wrapped.push_back('a');wrapped.push_back('o');
    std::array<uint8_t,16> mdA{},mdB{};md5(key.data(),16,mdA);md5(key.data()+16,16,mdB);Bytes aesKey(mdA.begin(),mdA.end());Bytes encrypted;
    if(!aesCbcPadded(wrapped,aesKey,mdB.data(),true,encrypted))return {};
    Bytes encoded={0xf2,0x81};encoded.insert(encoded.end(),encrypted.begin(),encrypted.end());return base64Encode(encoded.data(),encoded.size());
}

std::string urlEncode(const std::string& text,bool keepSpecial=false,bool keepComma=false){
    static constexpr char digits[]="0123456789ABCDEF";std::string out;
    for(uint8_t c:text){if((c>='a'&&c<='z')||(c>='A'&&c<='Z')||(c>='0'&&c<='9')||c=='-'||c=='_'||c=='.'||c=='~'||(keepSpecial&&(c=='*'||c=='+'))||(keepComma&&c==','))out+=char(c);else{out+='%';out+=digits[c>>4];out+=digits[c&15];}}return out;
}

std::string uuid4(){uint8_t b[16];randomBytes(b,16);b[6]=(b[6]&0x0f)|0x40;b[8]=(b[8]&0x3f)|0x80;const auto h=hex(b,16);return h.substr(0,8)+"-"+h.substr(8,4)+"-"+h.substr(12,4)+"-"+h.substr(16,4)+"-"+h.substr(20,12);}

struct Device {
    String deviceId, installId, cdid, openudid, clientudid;
};

String variantId(JsonVariantConst value) {
    if (value.is<const char*>()) return String(value.as<const char*>());
    if (value.is<uint64_t>()) return value.as<String>();
    return {};
}

bool validNumericId(const String& value) {
    if (value.isEmpty() || value.length() > 20) return false;
    for (char c : value) if (c < '0' || c > '9') return false;
    return true;
}

Device storedDevice(Preferences& p) {
    Device d{p.getString(DidKey,""),p.getString(IidKey,""),p.getString(CdidKey,""),
             p.getString(OpenKey,""),p.getString(ClientKey,"")};
    if (!validNumericId(d.deviceId) || !validNumericId(d.installId) || d.cdid.isEmpty() ||
        d.openudid.isEmpty() || d.clientudid.isEmpty()) return {};
    return d;
}

bool ensureClock() {
    if (time(nullptr) >= 1600000000) return true;
    configTime(0, 0, "ntp.aliyun.com", "pool.ntp.org");
    for (unsigned i = 0; i < 50 && time(nullptr) < 1600000000; ++i) delay(200);
    return time(nullptr) >= 1600000000;
}

uint64_t nowMs() {
    timeval tv{};
    if (gettimeofday(&tv, nullptr) == 0 && tv.tv_sec > 0)
        return uint64_t(tv.tv_sec) * 1000 + uint64_t(tv.tv_usec / 1000);
    return uint64_t(time(nullptr)) * 1000 + millis() % 1000;
}

String appUserAgent(bool oversea = true) {
    const String prefix = oversea ? "com.dragon.read.oversea.gp/" : "com.dragon.read/";
    return prefix + VersionCode + " (Linux; U; Android " + OsVersion + "; zh_CN; " + DeviceType +
        "; Build/S643.217451.03386707;tt-ok/3.12.13.4-tiktok)";
}

struct Reply { int status = -1; String body; };
Reply requestApp(const String& url, const std::vector<std::pair<String,String>>& headers, const String* post = nullptr) {
    Reply out;
    OnlineTlsClient client;
    client.setHandshakeTimeout(12);
    HTTPClient http;
    http.setConnectTimeout(12000);
    http.setTimeout(20000);
    http.setFollowRedirects(HTTPC_DISABLE_FOLLOW_REDIRECTS);
    if (!http.begin(client,url)) return out;
    for (const auto& h : headers) http.addHeader(h.first,h.second);
    out.status = post ? http.POST(*post) : http.GET();
    if (out.status > 0) out.body = http.getString();
    http.end();
    return out;
}

std::string appQuery(const Device& d, uint64_t ticket, const String& bookId = {}, const String& chapterId = {}, bool registerKey = false) {
    std::vector<std::pair<std::string,std::string>> fields={
        {"iid",d.installId.c_str()},{"device_id",d.deviceId.c_str()},{"ac","wifi"},{"channel",Channel},
        {"aid","1967"},{"app_name","novelapp"},{"version_code",VersionCode},{"version_name",VersionName},
        {"device_platform","android"},{"os","android"},{"ssmix","a"},{"device_type",DeviceType},
        {"device_brand",DeviceBrand},{"language","zh"},{"os_api",OsApi},{"os_version",OsVersion},
        {"manifest_version_code",VersionCode},{"resolution",Resolution},{"dpi",Dpi},
        {"update_version_code",VersionCode},{"_rticket",std::to_string(ticket)},{"host_abi",Abi},
        {"cdid",d.cdid.c_str()},{"openudid",d.openudid.c_str()}};
    if (!registerKey) {
        fields.emplace_back("item_ids",chapterId.c_str());
        fields.emplace_back("key_register_ts","0");
        fields.emplace_back("book_id",bookId.c_str());
        fields.emplace_back("req_type","1");
    }
    std::string out;
    for(const auto& f:fields){if(!out.empty())out+='&';out+=urlEncode(f.first);out+='=';out+=urlEncode(f.second,f.first!="item_ids",f.first=="item_ids");}
    return out;
}

std::vector<std::pair<String,String>> signedHeaders(const Device& d, const std::string& query, uint64_t ticket) {
    const uint32_t seconds=uint32_t(ticket/1000);
    uint8_t random[4];randomBytes(random,4);
    const uint32_t randValue=(uint32_t(random[0])<<24)|(uint32_t(random[1])<<16)|(uint32_t(random[2])<<8)|random[3];
    const std::string ladon=makeLadon(seconds),helios=makeLadon(seconds);
    const std::string argus=makeArgus(query,seconds,d.deviceId,randValue&0x7fffffff);
    uint8_t nonce[4];randomBytes(nonce,4);
    const std::string requestTag=std::to_string(ticket)+"-"+hex(nonce,4);
    return {
        {"User-Agent",appUserAgent()},{"Accept","application/json; charset=utf-8,application/x-protobuf"},
        {"Accept-Encoding","identity"},{"sdk-version","2"},{"passport-sdk-version","50564"},
        {"lc","101"},{"x-tt-store-region","cn-zj"},{"x-tt-store-region-src","did"},
        {"x-vc-bdturing-sdk-version","3.7.2.cn"},{"x-xs-from-web","0"},
        {"X-Ss-Req-Ticket",String(ticket)},{"x-reading-request",String(requestTag.c_str())},
        {"Cookie",String("store-region=cn-zj; store-region-src=did; install_id=")+d.installId},
        {"X-Khronos",String(seconds)},{"X-Ladon",String(ladon.c_str())},
        {"X-Helios",String(helios.c_str())},{"X-Argus",String(argus.c_str())}
    };
}

String jsonMessage(JsonDocument& json, const char* label, int status) {
    String message(label);
    if (status <= 0) return message + "：网络连接失败";
    if (status < 200 || status >= 300) return message + "：HTTP " + status;
    const char* detail=json["message"]|json["msg"]|"";
    if (*detail) return message + "：" + detail;
    if (!json["code"].isNull()) return message + "：服务返回 " + json["code"].as<String>();
    return message + "：响应无效";
}

bool parseReply(const Reply& reply, JsonDocument& json, const char* label, String& error) {
    if (reply.status < 200 || reply.status >= 300) {
        error=String(label)+"：HTTP "+reply.status;return false;
    }
    if (reply.body.isEmpty() || deserializeJson(json,reply.body) || json["code"]!=0 || !json["data"].is<JsonObjectConst>()) {
        error=jsonMessage(json,label,reply.status);return false;
    }
    return true;
}

bool registerDevice(Preferences& prefs, Device& device, String& error) {
    uint8_t raw[8];randomBytes(raw,sizeof(raw));device.openudid=hex(raw,sizeof(raw)).c_str();
    device.cdid=uuid4().c_str();device.clientudid=uuid4().c_str();
    const uint64_t ticket=nowMs();
    const std::vector<std::pair<std::string,std::string>> queryFields={
        {"ac","wifi"},{"channel",Channel},{"aid","1967"},{"app_name","novelapp"},
        {"version_code",VersionCode},{"version_name",VersionName},{"device_platform","android"},
        {"ssmix","a"},{"device_type",DeviceType},{"device_brand",DeviceBrand},{"language","zh"},
        {"os_api",OsApi},{"os_version",OsVersion},{"openudid",device.openudid.c_str()},
        {"manifest_version_code",VersionCode},{"resolution",Resolution},{"dpi",Dpi},
        {"update_version_code",VersionCode},{"_rticket",std::to_string(ticket)},{"cdid",device.cdid.c_str()}};
    std::string query;
    for(const auto& f:queryFields){if(!query.empty())query+='&';query+=urlEncode(f.first);query+='=';query+=urlEncode(f.second,f.first=="resolution");}
    JsonDocument body;
    body["magic_tag"]="ss_app_log";
    JsonObject header=body["header"].to<JsonObject>();
    header["display_name"]="番茄小说";header["update_version_code"]=73733;header["manifest_version_code"]=73733;
    header["aid"]=1967;header["channel"]=Channel;header["package"]="com.dragon.read";header["app_version"]=VersionName;
    header["version_code"]=73733;header["sdk_version"]="3.7.2.cn";header["os"]="Android";header["os_version"]=OsVersion;
    header["os_api"]=31;header["device_model"]=DeviceType;header["device_brand"]=DeviceBrand;header["device_manufacturer"]=DeviceBrand;
    header["cpu_abi"]=Abi;header["density_dpi"]=240;header["resolution"]="1280x720";header["language"]="zh";
    header["timezone"]=8;header["access"]="wifi";header["not_request_sender"]=0;header["rom_version"]=RomVersion;
    header["cdid"]=device.cdid;header["openudid"]=device.openudid;header["clientudid"]=device.clientudid;
    header["region"]="CN";header["tz_name"]="Asia/Shanghai";header["tz_offset"]=28800;header["sim_region"]="cn";
    header["req_id"]=uuid4();header["apk_first_install_time"]=ticket-86400000;header["is_system_app"]=0;header["sdk_flavor"]="china";
    body["_gen_time"]=ticket;
    String payload;serializeJson(body,payload);
    const String url=String(RegisterHost)+"/service/2/device_register/?"+query.c_str();
    const auto reply=requestApp(url,{{"Content-Type","application/json; charset=utf-8"},{"User-Agent",appUserAgent(false)},{"Accept-Encoding","identity"}},&payload);
    JsonDocument response;
    if(reply.status<200||reply.status>=300||reply.body.isEmpty()||deserializeJson(response,reply.body)){
        error=String("番茄 App 设备注册失败：HTTP ")+reply.status;return false;
    }
    device.deviceId=variantId(response["device_id_str"].isNull()?response["device_id"]:response["device_id_str"]);
    device.installId=variantId(response["install_id_str"].isNull()?response["install_id"]:response["install_id_str"]);
    if(!validNumericId(device.deviceId)||!validNumericId(device.installId)){
        error=jsonMessage(response,"番茄 App 设备注册失败",reply.status);return false;
    }
    prefs.putString(DidKey,device.deviceId);prefs.putString(IidKey,device.installId);prefs.putString(CdidKey,device.cdid);
    prefs.putString(OpenKey,device.openudid);prefs.putString(ClientKey,device.clientudid);
    return true;
}

bool ensureDevice(Preferences& prefs,Device& device,String& error){device=storedDevice(prefs);if(validNumericId(device.deviceId))return true;return registerDevice(prefs,device,error);}

bool registerContent(const Device& d,std::string& encoded){
    Bytes hardKey;if(!unhex(HardcodedKeyHex,hardKey))return false;
    uint8_t raw[8];randomBytes(raw,sizeof(raw));const std::string ivText=hex(raw,sizeof(raw));
    Bytes plain(16,0);writeLe64(plain.data(),decimalU64(d.deviceId));
    Bytes encrypted;if(!aesCbcPadded(plain,hardKey,reinterpret_cast<const uint8_t*>(ivText.data()),true,encrypted))return false;
    Bytes joined(ivText.begin(),ivText.end());joined.insert(joined.end(),encrypted.begin(),encrypted.end());
    encoded=base64Encode(joined.data(),joined.size());return true;
}

bool fetchV1Key(Preferences& prefs,const Device& d,String& key,String& error){
    const uint64_t ticket=nowMs();
    const std::string query=appQuery(d,ticket,{}, {},true);
    JsonDocument body;std::string content;
    if(!registerContent(d,content)){error="番茄内容密钥请求无法加密";return false;}
    body["content"]=content;body["keyver"]=1;String payload;serializeJson(body,payload);
    auto headers=signedHeaders(d,query,ticket);headers.emplace_back("Content-Type","application/json");
    const String url=String(ApiHost)+"/reading/crypt/registerkey?"+query.c_str();
    const auto reply=requestApp(url,headers,&payload);JsonDocument response;String parseError;
    if(!parseReply(reply,response,"番茄内容密钥获取失败",parseError)){error=parseError;return false;}
    const char* encrypted=response["data"]["key"]|"";Bytes raw,hardKey,plain;
    if(!*encrypted||!base64Decode(encrypted,raw)||raw.size()<32||!unhex(HardcodedKeyHex,hardKey)){
        error="番茄未返回有效内容密钥";return false;
    }
    if(!aesCbcPadded(Bytes(raw.begin()+16,raw.end()),hardKey,raw.data(),false,plain)){
        error="番茄内容密钥解密失败";return false;
    }
    key=hex(plain.data(),plain.size(),true).c_str();
    if(key.isEmpty())return false;
    prefs.putString(ContentKey,key);prefs.putString(ContentKeyDevice,d.deviceId);
    prefs.putUInt(ContentKeyTime,uint32_t(time(nullptr)));
    return true;
}

bool getV1Key(Preferences& prefs,const Device& d,String& key,String& error,bool force=false){
    if(!force){
        const String cached=prefs.getString(ContentKey,"");
        const String cachedDevice=prefs.getString(ContentKeyDevice,"");
        const uint32_t saved=prefs.getUInt(ContentKeyTime,0),now=uint32_t(time(nullptr));
        if(cachedDevice==d.deviceId&&cached.length()>=32&&saved&&now>=saved&&now-saved<7*86400){key=cached;return true;}
    }
    return fetchV1Key(prefs,d,key,error);
}

enum class FullResult { Ok, RequestFailed, NoChapter, DecryptFailed, CompressionFailed, Empty };

FullResult batchFull(const Device& d,const String& bookId,const String& chapterId,const String& key,
                     std::string& html,String& error){
    const uint64_t ticket=nowMs();
    const std::string query=appQuery(d,ticket,bookId,chapterId,false);
    const String url=String(ApiHost)+"/reading/reader/batch_full/v?"+query.c_str();
    const auto reply=requestApp(url,signedHeaders(d,query,ticket));
    AppJsonMemory jsonMemory;JsonDocument response(&jsonMemory);String parseError;
    if(!parseReply(reply,response,"番茄章节下载失败",parseError)){error=parseError;return FullResult::RequestFailed;}
    JsonVariantConst item=response["data"][chapterId.c_str()];
    if(item.is<JsonArrayConst>())item=item[0];
    if(!item.is<JsonObjectConst>()){error="番茄未返回本章内容";return FullResult::NoChapter;}
    const char* encoded=item["content"]|item["origin_content"]|"";
    if(!*encoded||!strcmp(encoded,"Invalid")){error="番茄返回的章节正文为空";return FullResult::Empty;}
    const int cryptStatus=item["crypt_status"]|0;
    const int compressStatus=item["compress_status"]|0;
    std::string raw(encoded),plain;
    if(cryptStatus==0){
        Bytes joined,keyBytes,cipher;
        if(!base64Decode(raw,joined)||joined.size()<32||!unhex(key.c_str(),keyBytes)){
            error="章节密文格式无效";return FullResult::DecryptFailed;
        }
        cipher.assign(joined.begin()+16,joined.end());
        Bytes decrypted;
        if(!aesCbcPadded(cipher,keyBytes,joined.data(),false,decrypted)){
            error="章节解密失败";return FullResult::DecryptFailed;
        }
        plain.assign(reinterpret_cast<const char*>(decrypted.data()),decrypted.size());
    } else plain=raw;
    if(!decodeBody(plain,compressStatus != 0,html)){error="章节解压失败";return FullResult::CompressionFailed;}
    static bool reportedGzip = false;
    if (!reportedGzip && plain.size() >= 2 && uint8_t(plain[0]) == 0x1f && uint8_t(plain[1]) == 0x8b) {
        Serial.printf("Y1 FQ gzip chapter decoded: %u bytes\n", unsigned(html.size()));
        reportedGzip = true;
    }
    if(html.find_first_not_of(" \r\n\t") == std::string::npos){error="章节正文为空";return FullResult::Empty;}
    error.clear();return FullResult::Ok;
}

}

bool fetchChapter(Preferences& preferences,const String& bookId,const String& chapterId,
                  std::string& html,String& error){
    html.clear();error.clear();
    if(!validNumericId(bookId)||!validNumericId(chapterId)){error="番茄书籍或章节编号无效";return false;}
    if(!ensureClock()){error="设备时间未校准，无法连接番茄阅读接口";return false;}
    Device device;
    if(!ensureDevice(preferences,device,error))return false;
    String key;
    if(!getV1Key(preferences,device,key,error))return false;
    auto result=batchFull(device,bookId,chapterId,key,html,error);
    if(result==FullResult::NoChapter||result==FullResult::DecryptFailed||result==FullResult::Empty){
        String refreshError;
        if(getV1Key(preferences,device,key,refreshError,true))
            result=batchFull(device,bookId,chapterId,key,html,error);
        else error=refreshError;
    }
    return result==FullResult::Ok;
}

} // namespace fqapp
