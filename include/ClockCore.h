#pragma once
#include <algorithm>
#include <cmath>
#include <stdint.h>
#include <string.h>
#include "DeviceConfig.h"
#include "PriceSources.h"

namespace btc {
enum class QuoteKind:uint8_t {LastTrade,BboMidpoint,ConvertedBboMidpoint};
inline bool due(uint32_t now, uint32_t deadline) { return int32_t(now - deadline) >= 0; }
inline bool validPrice(double price) { return std::isfinite(price) && price > 0 && price <= 1e9; }
inline bool freshTimestamp(uint32_t timestamp, uint32_t now, uint32_t maxAge = config::kQuoteMaxAgeSeconds) {
  return timestamp && timestamp <= uint64_t(now) + 10 && uint64_t(timestamp) + maxAge >= now;
}
inline bool priceDigits(double price, uint8_t digits[6]) {
  if (!validPrice(price) || price >= 999999.5) return false;
  uint32_t integer = uint32_t(std::floor(price + 0.5));
  for (int i = 5; i >= 0; --i) { digits[i] = integer % 10; integer /= 10; }
  return true;
}
inline int dialPosition(uint32_t mv, const uint16_t centers[5]) {
  // The grounded contact reads above zero on this board's calibrated ADC.
  // Contact order follows the assembled switch, not ascending resistor value.
  // Extend only the explicitly grounded contact to the lowest nonzero band's
  // edge, preserving the observed 142..309 mV readings in any wiring order.
  int grounded=-1,selected=-1;
  uint32_t firstNonzero=UINT16_MAX,best=config::kDialToleranceMv+1;
  bool tied=false;
  for (int i=0;i<5;++i) {
    if (!centers[i]) grounded=i;
    else firstNonzero=std::min<uint32_t>(firstNonzero,centers[i]);
    uint32_t distance=mv>=centers[i]?mv-centers[i]:centers[i]-mv;
    if (distance<best) {best=distance;selected=i;tied=false;}
    else if (distance==best) tied=true;
  }
  if (grounded>=0 && firstNonzero!=UINT16_MAX && firstNonzero>config::kDialToleranceMv &&
      mv<firstNonzero-config::kDialToleranceMv) return grounded;
  if (selected>=0 && !tied) return selected;
  return -1; // Open switch/transition: retain last stable setting.
}
struct Dial {
  int stable = 2, candidate = -1;
  Dial() = default;
  explicit Dial(int initial) : stable(initial) {}
  bool initialized = false;
  uint32_t since = 0;
  bool update(int value, uint32_t now) {
    if (candidate != value) { candidate = value; since = now; }
    if (value < 0 || uint32_t(now - since) < config::kDebounceMs) return false;
    bool changed = !initialized || stable != value;
    stable = value; initialized = true;
    return changed;
  }
};
struct SourceState {
  uint32_t availableAt = 0;
  uint8_t failures = 0;
};
class Rotation {
 public:
  SourceState states[kSourceCount] = {};
  int choose(uint32_t now, bool fxFresh) {
    for (size_t attempt = 0; attempt < kSourceCount; ++attempt) {
      size_t index = next_++ % kSourceCount;
      if ((!kSources[index].usdt || fxFresh) && due(now, states[index].availableAt)) return int(index);
    }
    return -1;
  }
  void started(size_t index, uint32_t now) { states[index].availableAt = now + kSources[index].minimumIntervalMs; }
  void success(size_t index) { states[index].failures = 0; }
  void failure(size_t index, uint32_t now, int status, uint32_t retryAfterMs = 0) {
    auto& state = states[index];
    state.failures = std::min<uint8_t>(state.failures + 1, 8);
    uint32_t delay = std::min<uint32_t>(600000, 5000U << (state.failures - 1));
    if (status == 429 || status == 418) delay = std::max<uint32_t>(delay, 60000);
    if (status == 401 || status == 403 || status == 404 || status == 451) delay = std::max<uint32_t>(delay, 3600000);
    delay = std::max(delay, std::min<uint32_t>(retryAfterMs, 86400000));
    state.availableAt = now + delay;
  }
 private:
  size_t next_ = 0;
};
struct FxRate {
  double usd = 0;
  uint32_t receivedAt = 0;
  bool fresh(uint32_t now) const { return std::isfinite(usd) && usd >= 0.5 && usd <= 1.5 && uint32_t(now - receivedAt) <= config::kFxMaxAgeMs; }
  bool normalize(double raw, bool usdt, uint32_t now, double& result) const {
    if (!validPrice(raw) || (usdt && !fresh(now))) return false;
    result = raw * (usdt ? usd : 1.0);
    return validPrice(result);
  }
};
// Display the first validated source immediately; independently confirm it
// in the background. Until confirmed, accept only moves within 1%. Later
// jumps over 5% still require two independent providers to agree within 1%.
class PriceGuard {
 public:
  double price = 0;
  uint32_t acceptedAt = 0;
  bool confirmed() const { return confirmed_; }
  // An independent observation can confirm a newer price without replacing
  // it, renewing its age, or seeding a pending jump from a late response.
  bool corroborate(double value, size_t source, uint32_t now) {
    if (!price || !validPrice(value) || uint32_t(now-acceptedAt)>=600000 ||
        std::abs(value/price-1)>(confirmed_?0.05:0.01)) return false;
    if (source!=initialSource_) confirmed_=true;
    return true;
  }
  bool accept(double value, size_t source, uint32_t now) {
    if (!validPrice(value)) return false;
    if (!price) {
      price=value;acceptedAt=now;initialSource_=source;return true;
    }
    if (corroborate(value,source,now)) {
      price = value; acceptedAt = now; pending_ = 0; return true;
    }
    if (pending_ && source != pendingSource_ && uint32_t(now - pendingAt_) <= 60000 && std::abs(value / pending_ - 1) <= 0.01) {
      price = value; acceptedAt = now; pending_ = 0; confirmed_=true; return true;
    }
    pending_ = value; pendingSource_ = source; pendingAt_ = now; return false;
  }
 private:
  bool confirmed_=false;
  size_t initialSource_=0;
  double pending_ = 0;
  size_t pendingSource_ = 0;
  uint32_t pendingAt_ = 0;
};
constexpr size_t kMaxCandles = 64; // At most 61 seconds or 61 minute-close samples.
// Preserve the full 64-bit quoted price while removing four padding bytes
// per candle. GCC/Clang generate safe unaligned loads; cache encoding stays
// explicit and compatible with existing 12-byte records on flash.
struct __attribute__((packed)) Sample { uint32_t timestamp; double price; };
static_assert(sizeof(Sample)==12,"Compact full-precision candle storage required");
struct HistoryView {
  Sample* samples;
  uint16_t capacity;
  uint16_t count = 0;
  HistoryView(Sample* storage,uint16_t size):samples(storage),capacity(size){}
  bool add(uint32_t time, double price) {
    if (!time || !validPrice(price) || count >= capacity || (count && time <= samples[count - 1].timestamp)) return false;
    samples[count++] = {time, price}; return true;
  }
};
// Worker/test values own their storage and copy independently. The five main
// caches instead use bounded views over exactly the samples each range needs.
struct History:HistoryView {
  Sample storage[kMaxCandles]={};
  History():HistoryView(storage,kMaxCandles){}
  History(const History& other):History(){*this=other;}
  History& operator=(const History& other){
    if(this!=&other){count=other.count;memcpy(storage,other.samples,count*sizeof(Sample));}
    return *this;
  }
};
struct Plot { uint8_t rows[21]; uint32_t valid = 0;uint16_t connectors[21]={}; };
inline bool plotPixel(const Plot& plot,unsigned row,unsigned col){
  return row<13&&col<21&&((plot.connectors[col]&(1U<<row))||((plot.valid&(1U<<col))&&plot.rows[col]==row));
}
inline Plot makePlot(const HistoryView& history, uint32_t now, uint32_t window, double live, uint32_t liveTime,const Sample* recent=nullptr,size_t recentCount=0) {
  Plot plot = {};
  if (!window || now < window) return plot;
  const uint32_t start = now - window;
  double prices[21] = {};
  uint32_t timestamps[21] = {};
  auto add = [&](uint32_t timestamp, double price) {
    if (timestamp < start || timestamp > now || !validPrice(price)) return;
    size_t column = std::min<size_t>(20, uint64_t(timestamp - start) * 21 / window);
    // An exchange's last trade can predate the newest closed candle. Select
    // by actual UTC time, so an older live quote cannot replace a newer point.
    if (timestamp < timestamps[column]) return;
    timestamps[column] = timestamp;
    prices[column] = price; plot.valid |= 1U << column;
  };
  for (size_t i = 0; i < history.count; ++i) add(history.samples[i].timestamp, history.samples[i].price);
  for(size_t i=0;i<recentCount;++i)add(recent[i].timestamp,recent[i].price);
  // The live tick occupies its actual bucket. Gaps remain gaps during outages.
  if (liveTime) add(liveTime, live);
  double low = 1e12, high = 0;
  for (size_t i = 0; i < 21; ++i) if (plot.valid & (1U << i)) { low = std::min(low, prices[i]); high = std::max(high, prices[i]); }
  if (!plot.valid) return plot;
  double margin = std::max(0.5, (high - low) * 0.1);
  double center = (high + low) * 0.5;
  double half = std::max(1.0, (high - low) * 0.5 + margin);
  low = center - half; high = center + half;
  for (size_t i = 0; i < 21; ++i) if (plot.valid & (1U << i))
    plot.rows[i] = uint8_t(12 - std::min(12, std::max(0, int(std::lround((prices[i] - low) * 12 / (high - low))))));
  // Draw a line between real samples at the source's normal resolution. A
  // minute candle spans several 5-minute-chart columns. These pixels are
  // graphical connectors, not invented historical samples; long gaps stay open.
  uint32_t candle=60;for(unsigned i=0;i<5;++i)if(window==config::kWindowSeconds[i])candle=config::kCandleSeconds[i];
  uint32_t maximumGap=std::max<uint32_t>(candle,(window+20)/21*2);
  int previous=-1;
  for(int col=0;col<21;++col)if(plot.valid&(1U<<col)){
    if(previous>=0&&timestamps[col]>=timestamps[previous]&&timestamps[col]-timestamps[previous]<=maximumGap){
      int x=previous,y=plot.rows[previous],targetY=plot.rows[col],dx=col-x,dy=-std::abs(targetY-y),sy=y<targetY?1:-1,error=dx+dy;
      for(;;){plot.connectors[x]|=uint16_t(1U<<y);if(x==col&&y==targetY)break;int twice=2*error;if(twice>=dy){error+=dy;++x;}if(twice<=dx){error+=dx;y+=sy;}}
    }
    previous=col;
  }
  return plot;
}
inline uint32_t staleAfterMs(uint32_t refreshMs) { return std::max<uint32_t>(30000, refreshMs * 3); }
inline bool validCredentials(const char* ssid, const char* password) {
  size_t s = strlen(ssid), p = strlen(password);
  if (!s || s > 32 || (p && (p < 8 || p > 64))) return false;
  if (p == 64) for (size_t i = 0; i < p; ++i)
    if (!((password[i] >= '0' && password[i] <= '9') || (password[i] >= 'a' && password[i] <= 'f') || (password[i] >= 'A' && password[i] <= 'F'))) return false;
  return true;
}
}
