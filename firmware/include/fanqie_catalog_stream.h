#pragma once
#include <ArduinoJson.h>
#include <string>
#include <cstring>

// Read the envelope and one JSON value at a time. Unknown top-level metadata
// is skipped without retaining it. The same reader handles network and SD.
namespace fqcatalog {
template<class Fill> class Reader {
    Fill fill; char buf[1024]; size_t pos=0, end=0;
    int peek() {
        if(pos==end) { pos=0; end=fill(buf,sizeof(buf)); if(end>sizeof(buf)) end=0; if(!end) return -1; }
        return static_cast<unsigned char>(buf[pos]);
    }
    int token() { int c; while ((c=peek())>=0 && c<=32) ++pos; return c; }
    bool take(int c) { if(token()!=c) return false; ++pos; return true; }
    bool value(std::string* dst) {
        int c=token(), depth=0; bool quote=false, escape=false;
        if(c<0 || c==',' || c=='}' || c==']') return false;
        bool scalar=c!='[' && c!='{' && c!='"';
        do {
            c=peek(); if(c<0) return scalar;
            if(scalar && (c<=32 || c==',' || c=='}' || c==']')) return true;
            ++pos; if(dst) dst->push_back(char(c));
            if(quote) { if(escape) escape=false; else if(c=='\\') escape=true; else if(c=='"') quote=false; }
            else if(c=='"') quote=true;
            else if(c=='[' || c=='{') ++depth;
            else if(c==']' || c=='}') --depth;
        } while(scalar || depth>0 || quote);
        return depth==0;
    }
    template<class Fn> bool seq(char open,char close,Fn fn) {
        if(!take(open)) return false;
        if(take(close)) return true;
        do { if(!fn()) return false; if(take(close)) return true; } while(take(','));
        return false;
    }
    template<class Fn> bool object(Fn fn) {
        return seq('{','}',[&]{ std::string k; return token()=='"' && value(&k) && take(':') && fn(k); });
    }
public:
    explicit Reader(Fill f):fill(f){}
    // WeRead returns either chapterInfos:[chapter,...] or book wrappers with
    // updated:[chapter,...]. Do not capture the wrapper as a single JSON value.
    template<class Row> bool walkWeRead(Row row) {
        bool found=false;
        auto node=[&](auto&& self,unsigned depth,bool inList)->bool {
            if(depth>12) return false;
            if(token()=='[') return seq('[',']',[&]{return self(self,depth+1,inList);});
            if(token()!='{') return value(nullptr);
            std::string record="{", field; bool hasId=false, hasChapters=false;
            bool ok=object([&](const std::string& key){
                if((key=="\"updated\"" || key=="\"chapterInfos\"") && token()=='[') {
                    hasChapters=true;
                    return self(self,depth+1,true);
                }
                if(key=="\"data\"" && !inList) return self(self,depth+1,false);
                if(inList && (key=="\"chapterUid\"" || key=="\"title\"" || key=="\"price\"" || key=="\"paid\"" || key=="\"wordCount\"" || key=="\"chapterIdx\"")) {
                    field.clear(); if(!value(&field)) return false;
                    if(record.size()>1) record+=','; record+=key;record+=':';record+=field;
                    if(key=="\"chapterUid\"") hasId=true;
                    return true;
                }
                return value(nullptr);
            });
            if (!ok) return false;
            if(hasId){found=true;record+='}';return row(record);}
            // Wrappers can have a title, but a chapter row without an ID
            // cannot safely be omitted from a complete catalog update.
            return hasChapters || record.size()==1;
        };
        return node(node,0,token()=='[') && token()<0 && found;
    }
    template<class Row> bool walk(bool online, Row row, int& code) {
        std::string raw; bool found=false;
        auto chapters=[&]{return seq('[',']',[&]{raw.clear(); return token()=='{' && value(&raw) && row(raw);});};
        if(!online && token()=='[') return chapters(); // legacy flat SD cache
        bool ok=object([&](const std::string& key){
            if(!online && key=="\"chapters\"") { found=true; return chapters(); }
            if(online && key=="\"code\"") {raw.clear(); if(!value(&raw)) return false; JsonDocument d;
                if(deserializeJson(d,raw) || !d.is<int>()) return false; code=d.as<int>(); return true;}
            if(online && key=="\"data\"" && token()=='{') return object([&](const std::string& field){
                if(field!="\"chapterListWithVolume\"") return value(nullptr);
                found=true; return seq('[',']',chapters);
            });
            return value(nullptr);
        });
        return ok && found && (!online || code==0);
    }
};
// Emit the existing SD cache format; serializeJson(std::string&) replaces its
// destination in ArduinoJson 7, so serialize rows separately from the SD batch.
template<class Write> class CacheWriter {
    Write write; std::string batch, line; bool first=true;
    bool flush() { bool ok=write(batch.data(), batch.size()); batch.clear(); return ok; }
public:
    explicit CacheWriter(Write w):write(w){}
    bool begin(const JsonDocument& meta) {
        if(meta.overflowed() || !serializeJson(meta, batch) || batch.back()!='}') return false;
        batch.pop_back(); batch += ",\"chapters\":["; return true;
    }
    bool append(const JsonDocument& row) {
        if(row.overflowed() || !serializeJson(row,line)) return false;
        if(!first) batch+=',';
        first=false; batch+=line;
        return batch.size()<4096 || flush();
    }
    bool finish() { batch+="]}"; return !first && flush(); }
};
}
