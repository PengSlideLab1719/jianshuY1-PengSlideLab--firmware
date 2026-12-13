#include "fanqie_catalog_stream.h"
#include <algorithm>
#include <cassert>
#include <iostream>
#include <vector>

int main(){
 for(auto count:{500,3500,10000}){
    std::string rows;
    for(int i=0;i<count;i++){
      if(i)rows+=',';
      rows+=R"({"chapterUid":)"+std::to_string(i+1)+R"(,"title":"第 )"+std::to_string(i+1)+R"( 章 \"[卷一]\"","wordCount":400,"ignored":{"x":[3]},"paid":true})";
    }
    for(int shape=0;shape<3;shape++){
      std::string src=shape==0?"{\"chapterInfos\":["+rows+"]}":shape==1?"{\"data\":{\"chapterInfos\":[{\"bookId\":2,\"updated\":["+rows+"]}]}}":"[{\"updated\":["+rows+"]}]";
      size_t rowMax=0;int seen=0;
      auto walk=[&](){size_t pos=0; auto fill=[&](char* p,size_t n){n=std::min({size_t(13),n,src.size()-pos});memcpy(p,src.data()+pos,n);pos+=n;return n;};fqcatalog::Reader<decltype(fill)> reader(fill);
        return reader.walkWeRead([&](auto& raw){JsonDocument doc;assert(!deserializeJson(doc,raw));rowMax=std::max(rowMax,raw.size());assert(doc["chapterUid"].as<int>()==++seen);assert(doc["title"].as<std::string>()=="第 "+std::to_string(seen)+" 章 \"[卷一]\"");assert(doc["wordCount"]==400 && doc["paid"]==true && doc["ignored"].isNull());return true;});};
      assert(walk() && seen==count && rowMax<128); seen=0;src.pop_back(); assert(!walk());
    }
    std::cout<<count<<" rows: flat, nested, and wrapped; truncated input rejected\n";
 }
 const auto checkRows = [](const std::string& body, bool expectedOk, int expectedRows) {
    size_t pos = 0;
    auto fill = [&](char* p, size_t n) {
      n = std::min({size_t(13), n, body.size() - pos});
      memcpy(p, body.data() + pos, n);
      pos += n;
      return n;
    };
    fqcatalog::Reader<decltype(fill)> reader(fill);
    int rows = 0;
    const bool ok = reader.walkWeRead([&](const auto&) { ++rows; return true; });
    assert(ok == expectedOk && rows == expectedRows);
 };
 checkRows(R"({"data":{"chapterInfos":[{"bookId":10,"title":"Book title","updated":[{"chapterUid":1,"title":"One"},{"chapterUid":2,"title":"Two"}]}]}})", true, 2);
 checkRows(R"({"data":{"chapterInfos":[{"bookId":10,"updated":[{"chapterUid":1,"title":"One"},{"chapterIdx":2,"title":"Two"},{"chapterUid":3,"title":"Three"}]}]}})", false, 1);
 std::cout << "Named wrappers accepted; chapter rows missing IDs reject the whole update\n";
}
