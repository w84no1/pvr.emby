#include "kodi/EmbyPVRClient.h"

#include <kodi/AddonBase.h>

class ATTR_DLL_LOCAL CEmbyAddon : public kodi::addon::CAddonBase {
public:
  CEmbyAddon() = default;

  ADDON_STATUS CreateInstance(const kodi::addon::IInstanceInfo& instance,
                              KODI_ADDON_INSTANCE_HDL& hdl) override {
    if (instance.IsType(ADDON_INSTANCE_PVR)) {
      kodi::Log(ADDON_LOG_INFO, "[pvr.emby] Creating Emby PVR client instance");
      hdl = new emby::EmbyPVRClient(instance);
      return ADDON_STATUS_OK;
    }
    return ADDON_STATUS_UNKNOWN;
  }
};

ADDONCREATOR(CEmbyAddon)
