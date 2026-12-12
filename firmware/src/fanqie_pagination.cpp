#include "fanqie_pagination.h"
#include <algorithm>
#include <cstdlib>

String FanqiePagination::signature() const {
    String key = "FQP2:";
    for (auto setting : {Setting::Size, Setting::Line, Setting::Paragraph, Setting::Margin, Setting::Indent,
                         Setting::Orientation, Setting::Hints, Setting::Progress}) key += String(settings_.get(setting)) + ":";
    return key + settings_.storage().getString("fontPath", "");
}

void FanqiePagination::bind(const String& path) {
    const auto rev = client_.bookRevision(), layoutRev = settings_.layoutChanges();
    if (bound_ && rev == revision_ && layoutRev == layoutRevision_ && path == path_) return;
    const auto slash = path.lastIndexOf('/');
    const String root = path.substring(0, slash);
    if (!bound_ || root_ != root || rev != revision_ || layoutRev != layoutRevision_) {
        invalidate();
        root_ = root; revision_ = rev; layoutRevision_ = layoutRev; layout_ = signature();
        index_.rows.clear(); next_ = measured_ = unsaved_ = 0;
        FanqieCatalog downloaded;
        client_.downloadedCatalog({root.substring(8), {}, {}}, downloaded);
        index_.rows.reserve(downloaded.size());
        for (const auto& ch : downloaded) index_.rows.push_back({strtoull(ch.id.c_str(), nullptr, 10)});
        cached_.assign(chapters(), {});
        auto f = sd_.open(root_ + "/.pages-v2");
        if (f && f.readStringUntil('\n') == layout_) {
            // Reuse whole records, including the unchanged prefix after an additional download.
            const size_t n = std::min(chapters(), (f.size() - f.position()) / sizeof(Cached));
            if (n) f.read(reinterpret_cast<uint8_t*>(cached_.data()), n * sizeof(Cached));
        }
        bound_ = true;
    }
    path_ = path;
    const auto id = strtoull(path.c_str() + slash + 1, nullptr, 10);
    const auto& rows = index_.rows;
    selected_ = std::find_if(rows.begin(), rows.end(), [&](const auto& r){ return r.id == id; }) - rows.begin();
}

void FanqiePagination::release() {
    if (!bound_ && !cached_.capacity() && !index_.rows.capacity()) return;
    if (bound_ && unsaved_ && revision_ == client_.bookRevision() && layoutRevision_ == settings_.layoutChanges()) store();
    invalidate();
    decltype(index_.rows){}.swap(index_.rows);
    decltype(cached_){}.swap(cached_);
    next_ = selected_ = measured_ = unsaved_ = 0;
}

fqpages::Place FanqiePagination::place(const Reader& reader) const {
    return done() && reader.path() == path_
        ? index_.at(selected_, reader.pageNumber()) : fqpages::Place{};
}

bool FanqiePagination::target(unsigned page, String& path, unsigned& local) const {
    size_t i;
    if (!done() || !index_.locate(page, i, local)) return false;
    path = root_ + '/' + String((unsigned long long)index_.rows[i].id) + ".txt";
    return sd_.exists(path);
}

void FanqiePagination::store() {
    auto f = sd_.open(root_ + "/.pages-v2", FILE_WRITE);
    if (f) { f.print(layout_); f.write('\n'); f.write(reinterpret_cast<const uint8_t*>(cached_.data()), cached_.size() * sizeof(Cached)); }
    unsaved_ = 0;
}

bool FanqiePagination::tick(const Reader& current) {
    if (!bound_ || next_ >= chapters()) return false;
    // Yield to keys/display after one layout slice or a small batch of cache hits.
    for (unsigned k = 0; k < 4 && next_ < chapters(); ++k) {
        auto& row = index_.rows[next_];
        auto& cache = cached_[next_];
        if (!probe_.ready()) {
            auto file = sd_.open(root_ + '/' + String((unsigned long long)row.id) + ".txt");
            if (!file || !file.size()) { ++next_; continue; }
            const uint32_t bytes = file.size(), stamp = file.getLastWrite();
            if (cache.id == row.id && cache.bytes == bytes && cache.stamp == stamp && cache.count) {
                row.count = cache.count; ++measured_; ++next_; continue;
            }
            cache = {row.id, bytes, stamp, 0};
            if (next_ == selected_ && current.indexComplete()) row.count = current.pageCount();
            else if (!probe_.beginTextMeasurement(file)) { ++next_; continue; }
        }
        if (probe_.ready()) {
            probe_.indexMore(5);
            if (!probe_.indexComplete()) break;
            row.count = probe_.pageCount(); probe_.close();
        }
        cache.count = row.count; ++measured_; ++next_;
        if (++unsaved_ == 32) store();
        break;
    }
    if (done() && unsaved_) store();
    return done();
}
