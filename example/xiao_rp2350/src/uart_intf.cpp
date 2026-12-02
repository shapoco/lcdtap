#include "uart_intf.hpp"

#include <cstdio>
#include <cstring>

#include "lcdtap/pico2/cdc_trx.hpp"
#include "lcdtap/pico2/json_intf.hpp"
#include "lcdtap/pico2/stats.hpp"
#include "uvc_out.hpp"

// =============================================================================
// XIAO-specific host param (outputInterface), bus switching and flash
// persistence, injected via JsonIntfCallbacks.
// =============================================================================

struct XiaoHostCtx {
  lcdtap::LcdTap* inst = nullptr;
  OutputInterface* currentOutIf = nullptr;
  SwitchIfaceFn switchIface = nullptr;
  SaveConfigFn saveConfig = nullptr;
  // setparams staging, seeded from the live value by beginSetParams.
  OutputInterface stagedOutIf = OutputInterface::UVC;
};

static XiaoHostCtx gHostCtx;
static JsonIntf gIf;

static_assert(NUM_HOST_PARAMS <= JSON_INTF_MAX_HOST_PARAMS,
              "grow JSON_INTF_MAX_HOST_PARAMS");

static int xiaoBuildHostParamChunk(int /*hostIdx*/, char* buf, int cap,
                                   void* ctx) {
  XiaoHostCtx& hc = *static_cast<XiaoHostCtx*>(ctx);
  // Not gated on the bus: every output works with every input bus.
  return snprintf(buf, static_cast<size_t>(cap),
                  "{\"id\":\"outputInterface\",\"type\":\"ENUM\","
                  "\"name\":\"Output Interface\",\"unit\":null,"
                  "\"options\":{\"UVC\":0,\"NTSC\":1,\"PAL\":2},"
                  "\"value\":%d",
                  static_cast<int>(*hc.currentOutIf));
}

static void xiaoBeginSetParams(void* ctx) {
  XiaoHostCtx& hc = *static_cast<XiaoHostCtx*>(ctx);
  hc.stagedOutIf = *hc.currentOutIf;
}

static bool xiaoStageHostParam(const char* key, int32_t value, void* ctx) {
  XiaoHostCtx& hc = *static_cast<XiaoHostCtx*>(ctx);
  if (strcmp(key, "outputInterface") == 0) {
    if (value >= 0 && value < static_cast<int32_t>(OUTPUT_INTERFACE_COUNT)) {
      hc.stagedOutIf = static_cast<OutputInterface>(value);
    }
    return true;
  }
  return false;
}

static bool xiaoCommitParams(const lcdtap::LcdTapConfig& cfg,
                             lcdtap::BusType /*oldBus*/, bool save, void* ctx) {
  XiaoHostCtx& hc = *static_cast<XiaoHostCtx*>(ctx);

  const OutputInterface newOutIf = outputInterfaceSanitize(hc.stagedOutIf);
  // The output interface is bound to clk_sys at boot. With UVC running, a
  // geometry change that alters the camera frame size needs a reboot too:
  // the size is part of the USB descriptors, which the PC only reads at
  // enumeration.
  const bool needReboot =
      (newOutIf != *hc.currentOutIf) ||
      (newOutIf == OutputInterface::UVC && uvcFrameSizeStale(cfg));

  if (!needReboot) {
    // Re-init even when the bus type is unchanged: a controller-family or
    // I2C-address change must reach the slave peripheral.
    hc.switchIface(cfg.busInterface);
  }

  // "save": false skips persistence, except when a reboot is needed: the
  // reboot re-reads flash, so an unsaved change would silently revert.
  if (save || needReboot) {
    ConfigFile toSave = {};
    toSave.libConfig = hc.inst->getConfig();
    toSave.outputInterface = static_cast<uint8_t>(newOutIf);
    hc.saveConfig(toSave);
  }

  return needReboot;
}

static int xiaoStatsCollect(lcdtap::StatEntry* out, int maxCount,
                            void* /*ctx*/) {
  return lcdtap::pico2::statsCollect(out, maxCount);
}

static void xiaoStatsReset(void* /*ctx*/) { lcdtap::pico2::statsReset(); }

// =============================================================================
// Public API
// =============================================================================

void uartIfInit(lcdtap::LcdTap* lcdtap, lcdtap::BusType* currentIface,
                OutputInterface* currentOutIf, SwitchIfaceFn switchIface,
                SaveConfigFn saveConfig) {
  gHostCtx.inst = lcdtap;
  gHostCtx.currentOutIf = currentOutIf;
  gHostCtx.switchIface = switchIface;
  gHostCtx.saveConfig = saveConfig;

  JsonIntfCallbacks cb;
  cb.ctx = &gHostCtx;
  cb.numHostParams = NUM_HOST_PARAMS;
  cb.hostParamAnchorSlot = static_cast<int>(HOST_PARAM_ANCHOR);
  cb.buildHostParamChunk = xiaoBuildHostParamChunk;
  cb.beginSetParams = xiaoBeginSetParams;
  cb.stageHostParam = xiaoStageHostParam;
  cb.commitParams = xiaoCommitParams;
  cb.statsCollect = xiaoStatsCollect;
  cb.statsReset = xiaoStatsReset;

  cdcTrxInit();
  jsonIntfInit(&gIf, lcdtap, currentIface, cdcTrxTransport(), cb);
}

bool uartIfRebootPending() { return jsonIntfRebootPending(&gIf); }

bool uartIfRespIdle() { return jsonIntfRespIdle(&gIf); }

void uartIfProcess() { jsonIntfProcess(&gIf); }
