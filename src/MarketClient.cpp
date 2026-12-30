#include <Arduino.h>
#include <HTTPClient.h>
#include <WiFi.h>
#include <WiFiClientSecure.h>
#include <time.h>
#include <sys/time.h>
#include "MarketClient.h"
#include "OtaUpdate.h"
#include "LivePrice.h"
#include "TlsGate.h"
#include "CooperativeTlsClient.h"
#include <atomic>
#include <memory>
#include <new>
#include <esp_heap_caps.h>

extern const uint8_t caBundle[] asm("_binary_data_cert_x509_crt_bundle_bin_start");
namespace {
QueueHandle_t requests=nullptr,results=nullptr,acknowledgments=nullptr;
std::atomic<uint32_t> stackFree{0};
// The worker waits for the main loop's response lease before reusing this.
market::Result response;
struct CacheJob{CandleStore* store=nullptr;btc::CandleSeries series;btc::CandleScale scale;uint64_t epochMs=0;} cacheJob;
std::atomic<bool> cachePending{false};
struct TradeScratchDeleter {
  void operator()(btc::TradeCandleScratch* scratch)const{
    if(scratch){scratch->~TradeCandleScratch();heap_caps_free(scratch);}
  }
};
class BoundedReader {
 public:
  BoundedReader(WiFiClient& stream, size_t limit) : stream_(stream), left_(limit), deadline_(millis()+20000) {}
  int read() {
    if (!left_ || btc::due(millis(),deadline_)) return -1;
    while (!stream_.available()) {
      if (!stream_.connected() || btc::due(millis(),deadline_)) return -1;
      delay(1);
    }
    int result = stream_.read();
    if (result >= 0) --left_;
    return result;
  }
  size_t readBytes(char* buffer, size_t length) {
    size_t count=0;
    while (count<length) { int value=read(); if (value<0) break; buffer[count++]=char(value); }
    return count;
  }
 private:
  WiFiClient& stream_; size_t left_; uint32_t deadline_;
};
int apiError(JsonVariantConst root) {
  if (btc::equals(root["code"],"50011") || btc::equals(root["code"],"429000")) return 429;
  for (JsonVariantConst value : root["error"].as<JsonArrayConst>()) {
    const char* text=value.as<const char*>();
    if (text && (strstr(text,"Rate limit") || strstr(text,"Throttled"))) return 429;
  }
  return 0;
}
void fetch(const market::Request& request) {
  response.ok=false;response.deferred=false; response.status=0; response.retryAfterMs=0;
  response.quote={}; response.history.count=0;for(auto& candles:response.candles)candles={};
  response.candleAttemptMask=response.candleCoverageMask=0;response.candleSnapshotMs=response.candleOldestMs=response.candleNewestMs=0;
  response.request=request;response.cacheEpochMs=0;
  if(request.kind==market::Kind::SaveCache){response.ok=cacheJob.store&&cacheJob.store->save(request.window,cacheJob.series,cacheJob.scale,cacheJob.epochMs);response.cacheEpochMs=cacheJob.epochMs;return;}
  if (WiFi.status()!=WL_CONNECTED || time(nullptr)<config::kMinimumEpoch) return;
  bool history=request.kind==market::Kind::History;
  if (request.source>=btc::kSourceCount || request.window>=5) return;
  bool candleHistory=request.kind==market::Kind::Candles;
  bool trades=(history&&request.window<2)||candleHistory;
  if(trades&&request.source!=0&&request.source!=2)return;
  if(candleHistory)response.candleAttemptMask=request.source==2&&request.window<2?0x03:0x1F;
  uint32_t endEpoch=request.epoch;
  uint32_t historyStart=history?btc::historyRequestStart(request.window,request.epoch,request.start):0;
  if(history&&!trades&&request.source==2){
    endEpoch=std::min<uint32_t>(request.epoch,historyStart+24*config::kCandleSeconds[request.window]);
  }
  size_t capacity=trades?512:history?btc::historyCapacity(request.source==2,request.window,endEpoch,historyStart):2048;
  // Reserve both the object pool and five-range chronological trade-ID scratch
  // before opening TLS. Scratch is data-heap allocated, not added to the stack.
  size_t reservedBytes=request.kind==market::Kind::Ota?4096:capacity+(candleHistory?sizeof(btc::TradeCandleScratch):0);
  bool allowPause=request.kind==market::Kind::Ota||candleHistory;
  if (!live::prepareHttp(reservedBytes,30000,false,allowPause)){response.deferred=true;return;}
  btc::TlsLease handshake;
  uint32_t waitingAt=millis();
  while (!handshake.acquire() && uint32_t(millis()-waitingAt)<15000) delay(5);
  if (!handshake){response.deferred=true;return;}
  // A stream handshake can finish and consume RAM after the first reservation.
  if (!live::prepareHttp(reservedBytes,30000,true,allowPause)){response.deferred=true;return;}
  if (request.kind==market::Kind::Ota) {
    response.ok=ota::checkAndInstall();return;
  }
  std::unique_ptr<btc::TradeCandleScratch,TradeScratchDeleter> tradeScratch;
  if(candleHistory){
    void* memory=heap_caps_malloc(sizeof(btc::TradeCandleScratch),MALLOC_CAP_INTERNAL|MALLOC_CAP_8BIT);
    if(!memory){response.deferred=true;return;}
    tradeScratch.reset(new(memory)btc::TradeCandleScratch());
  }
  String url;
  // Reserve the contiguous JSON pool before TLS fragments the ESP32 heap.
  // Incremental chart requests reserve only the missing range plus overlap.
  DynamicJsonDocument document(capacity);
  if (!document.capacity()) {
    Serial.printf("Market JSON allocation failed: %u free; largest %u\n",ESP.getFreeHeap(),ESP.getMaxAllocHeap());
    return;
  }
  if (!history&&!candleHistory) url=btc::kSources[request.source].url;
  else if(trades)url=request.source==2?String("https://www.bitstamp.net/api/v2/transactions/btcusd/?time=")+String(request.window<2?"minute":"hour"):String("https://api.exchange.coinbase.com/products/BTC-USD/trades?limit=")+String(candleHistory?1000U:100U);
  else {
    uint32_t interval=config::kCandleSeconds[request.window];
    uint32_t start=btc::historyRequestStart(request.window,request.epoch,request.start);
    if (request.source==1)
      url="https://api.kraken.com/0/public/OHLC?pair=XBTUSD&interval="+String(interval/60)+"&since="+String(start-interval);
    else
      url="https://www.bitstamp.net/api/v2/ohlc/btcusd/?step="+String(interval)+"&limit="+String((endEpoch/interval*interval-start)/interval)+"&end="+String(endEpoch/interval*interval-1)+"&exclude_current_candle=true";
  }
  CooperativeTlsClient tls;
  tls.setCACertBundle(caBundle); tls.setHandshakeTimeout(20); tls.setTimeout(6);
  HTTPClient http;
  http.setConnectTimeout(6000); http.setTimeout(6000);
  http.setReuse(false); http.useHTTP10(true); // Raw stream has no chunk framing.
  http.setFollowRedirects(HTTPC_DISABLE_FOLLOW_REDIRECTS);
  if (!http.begin(tls,url)) return;
  http.setUserAgent("BitcoinClock/1.0");
  http.addHeader("Accept","application/json");
  http.addHeader("Accept-Encoding","identity"); http.addHeader("Cache-Control","no-cache");
  const char* headers[]={"Retry-After","Age","Date","Content-Type","Content-Encoding","Transfer-Encoding"};
  http.collectHeaders(headers,6);
  size_t maximum=candleHistory?4U*1024*1024:history?160000:8192;
  response.status=http.GET();
  response.epoch=uint32_t(time(nullptr));
  response.retryAfterMs=btc::retryAfter(http.header("Retry-After").c_str(),response.epoch);
  if (response.status==200 && http.getSize()<=int(maximum) &&
      http.header("Content-Type").startsWith("application/json") &&
      (http.header("Content-Encoding").isEmpty() || http.header("Content-Encoding")=="identity") &&
      http.header("Transfer-Encoding").isEmpty()) {
    String age=http.header("Age");
    uint32_t serverDate=btc::httpDate(http.header("Date").c_str());
    bool cached = !age.isEmpty() && age.toInt()>15;
    // All providers supply HTTP Date. This catches old cached responses even
    // when the ticker itself has no price timestamp.
    if (!cached && btc::freshTimestamp(serverDate,response.epoch,20)) {
      size_t bound=maximum;if(http.getSize()>=0)bound=std::min<size_t>(bound,http.getSize());
      BoundedReader reader(*http.getStreamPtr(),bound);
      if(candleHistory){
        uint64_t utcMs=uint64_t(response.epoch)*1000;
#ifdef ARDUINO
        timeval value;gettimeofday(&value,nullptr);utcMs=uint64_t(value.tv_sec)*1000+unsigned(value.tv_usec)/1000;
#endif
        btc::TradeCandleHorizon horizon;
        response.ok=btc::parseTradeCandleRanges(reader,document,request.source==2,response.candleAttemptMask,utcMs,response.candles,response.quote,*tradeScratch,horizon,[](){delay(1);});
        if(response.ok){
          response.candleSnapshotMs=utcMs;response.candleOldestMs=horizon.oldestMs;response.candleNewestMs=horizon.newestMs;
          // Coinbase's bounded latest-trade page remains explicitly partial,
          // even when its recent trades happen to populate many columns.
          if(request.source==2)response.candleCoverageMask=btc::candleHistoryCoverage(response.candles,response.candleAttemptMask,utcMs,horizon);
        }
        http.end();tls.stop();return;
      }
      if(trades){response.ok=btc::parseRecentTrades(reader,document,request.source==2,request.window,response.epoch,response.history);http.end();tls.stop();return;}
      if (document.capacity()) {
        DeserializationError error;
        StaticJsonDocument<768> filter;
        if(history)btc::historyFilter(filter,request.source==2);
        else btc::quoteFilter(filter,btc::kSources[request.source].provider);
        error=deserializeJson(document,reader,DeserializationOption::Filter(filter),DeserializationOption::NestingLimit(12));
        if (!error) {
          response.epoch=uint32_t(time(nullptr));
          response.ok=history ? btc::parseHistory(document.as<JsonVariantConst>(),request.source==2,request.window,endEpoch,response.history,historyStart)
                              : btc::parseQuote(btc::kSources[request.source].provider,document.as<JsonVariantConst>(),response.epoch,response.quote);
          // Without an exchange timestamp, use the validated HTTP Date.
          // Finishing a slow read must not make a cached snapshot look newer.
          if(response.ok&&!history&&!response.quote.timestamp)response.epoch=serverDate;
          if (!response.ok) { int code=apiError(document.as<JsonVariantConst>()); if (code) response.status=code; }
        } else Serial.printf("%s JSON failed: %s\n",btc::kSources[request.source].name,error.c_str());
      }
    }
  }
  http.end(); tls.stop();
}
void worker(void*) {
  market::Request request;
  for (;;) if (xQueueReceive(requests,&request,portMAX_DELAY)==pdTRUE) {
    fetch(request); response.receivedAt=millis();
    delay(2);
    const market::Result* reply=&response;
    xQueueSend(results,&reply,portMAX_DELAY);
    bool consumed=false;xQueueReceive(acknowledgments,&consumed,portMAX_DELAY);
#ifdef ARDUINO
    stackFree=uxTaskGetStackHighWaterMark(nullptr);
#endif
  }
}
}
namespace market {
bool begin() {
  requests=xQueueCreate(1,sizeof(Request));results=xQueueCreate(1,sizeof(const Result*));acknowledgments=xQueueCreate(1,sizeof(bool));
  auto cleanup=[](){if(requests)vQueueDelete(requests);if(results)vQueueDelete(results);if(acknowledgments)vQueueDelete(acknowledgments);requests=results=acknowledgments=nullptr;};
  if (!requests || !results || !acknowledgments) {cleanup();return false;}
  // TLS certificate/key calculations can run continuously for several seconds.
  // Share the idle task's priority so those calculations cannot starve IDLE0
  // or restart the device while the independent stream/display keep running.
  // Device measurements left >6 KiB of the old 16 KiB stack unused even for
  // manifest verification. Keep a 4 KiB margin with a 14 KiB worker.
  if(xTaskCreatePinnedToCore(worker,"btc-http",14336,nullptr,0,nullptr,0)!=pdPASS){cleanup();return false;}
  return true;
}
bool send(const Request& request) { return requests && xQueueSend(requests,&request,0)==pdTRUE; }
bool sendCache(CandleStore& store,uint8_t window,const btc::CandleSeries& series,const btc::CandleScale& scale,uint64_t epochMs){
  bool expected=false;if(!requests||window>=5||!cachePending.compare_exchange_strong(expected,true))return false;
  cacheJob.store=&store;cacheJob.series=series;cacheJob.scale=scale;cacheJob.epochMs=epochMs;
  if(send({Kind::SaveCache,0,window,uint32_t(epochMs/1000)}))return true;
  cachePending=false;return false;
}
bool receive(ResultLease& result){return !result.value_&&results&&xQueueReceive(results,&result.value_,0)==pdTRUE;}
ResultLease::~ResultLease(){if(value_&&acknowledgments){if(value_->request.kind==Kind::SaveCache)cachePending=false;bool consumed=true;xQueueSend(acknowledgments,&consumed,0);}}
uint32_t stackRemaining(){return stackFree.load();}
}
