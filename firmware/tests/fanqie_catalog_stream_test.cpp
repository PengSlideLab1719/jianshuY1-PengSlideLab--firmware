#include "fanqie_catalog_stream.h"
#include "fanqie_serial.h"
#include <algorithm>
#include <cassert>
#include <iostream>

int main(){
 for(int count : {500,3500,10000}) {
    auto title=[](int i){return std::string("第")+std::to_string(i)+"章 · 测试\\\"[卷,一]";};
    std::string net=R"({"other":{"x":true},"data":{"chapterListWithVolume":[[)", cache;
    for(int i=1;i<=count;++i){
        if(i==count/2)net+="],["; else if(i!=1)net+=',';
        JsonDocument row; row["itemId"]=std::to_string(7290000000000000000ULL+i);row["title"]=title(i);row["realChapterOrder"]=i;
        std::string line;serializeJson(row,line);net+=line;
    }
    net+=R"(]]},"code":0})";
    auto walk=[](const std::string& src,bool online,auto row){size_t pos=0;int code=-1;
        auto fill=[&](char* p,size_t n){n=std::min({n,size_t(13),src.size()-pos});memcpy(p,src.data()+pos,n);pos+=n;return n;};
        fqcatalog::Reader<decltype(fill)> reader(fill);return reader.walk(online,row,code);};
    unsigned blocks=0;auto write=[&](const char* p,size_t n){++blocks;cache.append(p,n);return true;};fqcatalog::CacheWriter<decltype(write)> writer(write);
    JsonDocument meta;meta["title"]="合成目录";meta["cover"]="cover";assert(writer.begin(meta));int index=0;
    assert(walk(net,true,[&](auto& raw){JsonDocument row;assert(!deserializeJson(row,raw));++index;assert(row["title"]==title(index));assert(row["realChapterOrder"]==index);row["newArrival"]=(index==count);return writer.append(row);}));
    assert(index==count && writer.finish() && blocks>1);index=0;
    assert(walk(cache,false,[&](auto& raw){JsonDocument row;assert(!deserializeJson(row,raw));++index;assert(row["title"]==title(index) && row["itemId"].template as<uint64_t>()==7290000000000000000ULL+index);assert(row["newArrival"].template as<bool>()==(index==count));return true;}));assert(index==count);
    auto accept=[](auto&){return true;};assert(!walk(net.substr(0,net.size()/2),true,accept));assert(!walk(cache.substr(0,cache.size()-1),false,accept));assert(walk("[{\"itemId\":123}]",false,accept));std::cout<<count<<" chapters round trip OK, writes="<<blocks<<"\n";
 }
}
