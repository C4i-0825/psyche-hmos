#ifndef PSYCHE_SURFACE_SHIM_H
#define PSYCHE_SURFACE_SHIM_H

#include "iremote_broker.h"
#include "refbase.h"

namespace OHOS {

class IBufferProducer : public IRemoteBroker {
public:
    DECLARE_INTERFACE_DESCRIPTOR(u"surf.IBufferProducer");
};

class Surface : public RefBase {
public:
    static sptr<Surface> CreateSurfaceAsProducer(sptr<IBufferProducer> &producer);
};

} // namespace OHOS

#endif // PSYCHE_SURFACE_SHIM_H
