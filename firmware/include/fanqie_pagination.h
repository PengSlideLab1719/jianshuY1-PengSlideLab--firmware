#pragma once
#include "fanqie.h"
#include "fanqie_pages.h"
#include "reader.h"

class FanqiePagination {
public:
    FanqiePagination(Screen& screen, Settings& settings, fs::FS& sd, FanqieClient& client)
        : probe_(screen, settings, sd), settings_(settings), sd_(sd), client_(client) {}
    void bind(const String& path);
    void invalidate() { bound_ = false; probe_.close(); }
    void release();
    bool tick(const Reader& current);
    fqpages::Place place(const Reader& reader) const;
    bool target(unsigned page, String& path, unsigned& local) const;
    unsigned measured() const { return measured_; }
    size_t chapters() const { return index_.rows.size(); }
    bool done() const { return bound_ && next_ == chapters() && revision_ == client_.bookRevision() && layoutRevision_ == settings_.layoutChanges(); }
private:
    struct Cached { uint64_t id; uint32_t bytes, stamp, count; };
    void store();
    String signature() const;
    Reader probe_;
    Settings& settings_; fs::FS& sd_; FanqieClient& client_;
    bool bound_ = false;
    String root_, layout_, path_;
    unsigned revision_ = 0, layoutRevision_ = 0, measured_ = 0, unsaved_ = 0;
    size_t selected_ = 0, next_ = 0;
    fqpages::Index index_;
    OnlineCatalogRows<Cached> cached_;
};
