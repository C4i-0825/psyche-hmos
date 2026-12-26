#include "camera/v1_0/icamera_host.h"
#include "camera/v1_0/camera_host_stub.h"
#include "camera/v1_0/icamera_device.h"
#include "camera/v1_0/camera_device_stub.h"
#include "camera/v1_0/istream_operator.h"
#include "camera/v1_0/stream_operator_stub.h"
#include "camera/v1_0/ioffline_stream_operator.h"
#include "camera/v1_0/icamera_host_callback.h"
#include "camera/v1_0/icamera_device_callback.h"
#include "camera/v1_0/istream_operator_callback.h"
#include "camera/v1_0/types.h"

#include "camera_metadata_info.h"
#include "camera_metadata_operator.h"
#include "camera_device_ability_items.h"
#include "metadata_utils.h"

#include "surface_shim.h"
#include <native_window/external_window.h>
#include <native_window/buffer_handle.h>

#include "object_collector.h"
#include "iservmgr_hdi.h"
#include "hdf_remote_service.h"
#include "hdf_device_class.h"
#include "message_parcel.h"
#include "ipc_skeleton.h"

#include <atomic>
#include <cerrno>
#include <cstdio>
#include <cstring>
#include <dlfcn.h>
#include <fcntl.h>
#include <map>
#include <memory>
#include <mutex>
#include <pthread.h>
#include <semaphore.h>
#include <signal.h>
#include <sys/ioctl.h>
#include <linux/dma-buf.h>
#include <sys/mman.h>
#include <thread>
#include <time.h>
#include <unistd.h>
#include <vector>

extern "C" int SetParameter(const char *key, const char *value);
extern "C" void *LoadHdiImpl(const char *desc, const char *serviceName) {
    (void)desc; (void)serviceName;
    return nullptr;
}

constexpr uint64_t kCamBufUsage = (1ULL << 0) | (1ULL << 1) | (1ULL << 3) | (1ULL << 8) | (1ULL << 9); /* CPU_READ | CPU_WRITE | MEM_DMA | HW_RENDER | HW_TEXTURE */

using namespace OHOS;
using namespace OHOS::HDI::Camera::V1_0;
constexpr CamRetCode CAM_OK = CamRetCode::NO_ERROR;

namespace {

constexpr char SERVICE_NAME[] = "camera_service";
constexpr char SERVICE_DESCRIPTOR[] = "ohos.hdi.camera.v1_0.ICameraHost";
constexpr char CAMERA_ID_BACK[] = "lcam001";
constexpr char CAMERA_ID_FRONT[] = "lcam002";
constexpr char SHM_PATH[] = "/data/service/el1/public/psyche_cam_ipc/cam_shm.bin";

constexpr uint32_t PSYCHE_CAM_SHM_MAGIC = 0x5043414DU;
constexpr uint32_t PSYCHE_CAM_MAX_DATA  = 1920U * 1080U * 3U / 2U;

struct PsycheCamShm {
    volatile uint32_t magic;
    volatile uint32_t cmd_active;
    volatile uint32_t req_width;
    volatile uint32_t req_height;
    volatile uint32_t cur_width;
    volatile uint32_t cur_height;
    volatile uint32_t state;
    volatile uint32_t write_seq;
    volatile uint64_t frame_seq;
    volatile uint64_t timestamp_ns;
    volatile uint32_t format;
    volatile uint32_t y_size;
    volatile uint32_t uv_size;
    volatile uint32_t req_cam_id;
    uint8_t data[PSYCHE_CAM_MAX_DATA];
};

PsycheCamShm *g_shm = nullptr;
volatile sig_atomic_t g_stopping = 0;
sem_t g_stopWake;

void StopSignal(int) {
    int saved = errno;
    g_stopping = 1;
    sem_post(&g_stopWake);
    errno = saved;
}

bool OpenShm() {
    if (g_shm != nullptr) return true;
    int fd = open(SHM_PATH, O_RDWR | O_CREAT, 0666);
    if (fd < 0) {
        std::printf("[cam-hdi] open %s failed errno=%d\n", SHM_PATH, errno);
        return false;
    }
    if (ftruncate(fd, static_cast<off_t>(sizeof(PsycheCamShm))) != 0) {
        std::printf("[cam-hdi] ftruncate failed errno=%d\n", errno);
        close(fd);
        return false;
    }
    void *p = mmap(nullptr, sizeof(PsycheCamShm), PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    close(fd);
    if (p == MAP_FAILED || p == nullptr) {
        std::printf("[cam-hdi] mmap failed errno=%d\n", errno);
        return false;
    }
    g_shm = static_cast<PsycheCamShm *>(p);
    return true;
}

template <typename T>
void AddTag(std::shared_ptr<OHOS::Camera::CameraMetadata> &meta, uint32_t tag, const std::vector<T> &vals) {
    if (!vals.empty()) {
        meta->addEntry(tag, vals.data(), vals.size());
    }
}

std::vector<uint8_t> BuildCameraAbility(bool isFront) {
    auto meta = std::make_shared<OHOS::Camera::CameraMetadata>(96, 8192);

    AddTag<uint8_t>(meta, OHOS_ABILITY_CAMERA_POSITION, {
        static_cast<uint8_t>(isFront ? OHOS_CAMERA_POSITION_FRONT : OHOS_CAMERA_POSITION_BACK)
    });
    AddTag<uint8_t>(meta, OHOS_ABILITY_CAMERA_TYPE, { OHOS_CAMERA_TYPE_WIDE_ANGLE });
    AddTag<uint8_t>(meta, OHOS_ABILITY_CAMERA_CONNECTION_TYPE, { OHOS_CAMERA_CONNECTION_TYPE_BUILTIN });
    AddTag<int32_t>(meta, OHOS_SENSOR_ORIENTATION, { isFront ? 270 : 90 });
    AddTag<uint8_t>(meta, OHOS_ABILITY_CAMERA_MODES, { 0, 1, 2, 3, 12 });
    AddTag<uint8_t>(meta, OHOS_ABILITY_FLASH_AVAILABLE, { OHOS_CAMERA_FLASH_FALSE });
    AddTag<uint8_t>(meta, OHOS_ABILITY_MUTE_MODES, { OHOS_CAMERA_MUTE_MODE_SOLID_COLOR_BLACK });
    AddTag<uint8_t>(meta, OHOS_CONTROL_CAPTURE_MIRROR_SUPPORTED, { OHOS_CAMERA_MIRROR_OFF });

    AddTag<uint8_t>(meta, OHOS_CONTROL_AE_AVAILABLE_MODES, { OHOS_CAMERA_AE_MODE_ON });
    AddTag<uint8_t>(meta, OHOS_CONTROL_AF_AVAILABLE_MODES, {
        OHOS_CAMERA_AF_MODE_CONTINUOUS_PICTURE,
        OHOS_CAMERA_AF_MODE_CONTINUOUS_VIDEO,
        OHOS_CAMERA_AF_MODE_AUTO,
        OHOS_CAMERA_AF_MODE_OFF
    });
    AddTag<uint8_t>(meta, OHOS_CONTROL_AWB_AVAILABLE_MODES, { OHOS_CAMERA_AWB_MODE_AUTO });
    AddTag<int32_t>(meta, OHOS_ABILITY_FPS_RANGES, { 15, 30, 30, 30 });
    AddTag<float>(meta, OHOS_ABILITY_ZOOM_RATIO_RANGE, { 1.0f, 1.0f });
    AddTag<int32_t>(meta, OHOS_SENSOR_INFO_ACTIVE_ARRAY_SIZE, { 0, 0, 1280, 720 });
    AddTag<float>(meta, OHOS_SENSOR_INFO_PHYSICAL_SIZE, { 6.4f, 4.8f });
    AddTag<int32_t>(meta, OHOS_JPEG_ORIENTATION, { OHOS_CAMERA_JPEG_ROTATION_0 });
    AddTag<uint8_t>(meta, OHOS_JPEG_QUALITY, { OHOS_CAMERA_JPEG_LEVEL_HIGH });

    AddTag<int32_t>(meta, OHOS_ABILITY_STREAM_AVAILABLE_BASIC_CONFIGURATIONS, {
        OHOS_CAMERA_FORMAT_YCRCB_420_SP, 640, 480,
        OHOS_CAMERA_FORMAT_YCRCB_420_SP, 1280, 720,
        OHOS_CAMERA_FORMAT_YCRCB_420_SP, 1920, 1080,
        OHOS_CAMERA_FORMAT_JPEG, 640, 480,
        OHOS_CAMERA_FORMAT_JPEG, 1280, 720,
    });

    constexpr int32_t END = -1;
    std::vector<int32_t> ext;
    const int32_t modes[] = { 0, 1, 2, 3, 12 };
    for (int32_t m : modes) {
        ext.push_back(m);
        ext.push_back(0); /* PREVIEW */
        ext.insert(ext.end(), {
            OHOS_CAMERA_FORMAT_YCRCB_420_SP, 640, 480, 30, 15, 30, END,
            OHOS_CAMERA_FORMAT_YCRCB_420_SP, 1280, 720, 30, 15, 30, END,
            OHOS_CAMERA_FORMAT_YCRCB_420_SP, 1920, 1080, 30, 15, 30, END,
            END
        });
        ext.push_back(1); /* VIDEO */
        ext.insert(ext.end(), {
            OHOS_CAMERA_FORMAT_YCRCB_420_SP, 640, 480, 30, 15, 30, END,
            OHOS_CAMERA_FORMAT_YCRCB_420_SP, 1280, 720, 30, 15, 30, END,
            END
        });
        ext.push_back(2); /* PHOTO */
        ext.insert(ext.end(), {
            OHOS_CAMERA_FORMAT_JPEG, 640, 480, 30, 15, 30, END,
            OHOS_CAMERA_FORMAT_JPEG, 1280, 720, 30, 15, 30, END,
            END
        });
        ext.push_back(END);
    }
    AddTag<int32_t>(meta, OHOS_ABILITY_STREAM_AVAILABLE_EXTEND_CONFIGURATIONS, ext);

    std::vector<uint8_t> out;
    OHOS::Camera::MetadataUtils::ConvertMetadataToVec(meta, out);
    std::printf("[cam-hdi] Built CameraAbility(front=%d) metadata bytes=%zu\n", isFront ? 1 : 0, out.size());
    return out;
}

struct StreamState {
    StreamInfo info{};
    sptr<Surface> surface;
    OHNativeWindow *nativeWindow = nullptr;
    int32_t pushedCount = 0;
};

struct ActiveCapture {
    int32_t captureId = 0;
    std::vector<int32_t> streamIds;
    bool shutter = false;
    int32_t sent = 0;
};

class PsycheStreamOperator : public IStreamOperator {
public:
    PsycheStreamOperator(const sptr<IStreamOperatorCallback> &cb, uint32_t camIdx)
        : cb_(cb), camIdx_(camIdx) {}
    ~PsycheStreamOperator() override { StopAll(); }

    void StopAll() {
        {
            std::lock_guard<std::mutex> lk(mtx_);
            activeCaptures_.clear();
            capturing_.store(false);
        }
        if (worker_.joinable()) worker_.join();
        if (g_shm != nullptr) g_shm->cmd_active = 0;
        std::lock_guard<std::mutex> lk(mtx_);
        for (auto &kv : streams_) {
            if (kv.second.nativeWindow != nullptr) {
                OH_NativeWindow_DestroyNativeWindow(kv.second.nativeWindow);
                kv.second.nativeWindow = nullptr;
            }
            kv.second.surface = nullptr;
        }
        streams_.clear();
    }

    int32_t IsStreamsSupported(OperationMode mode, const std::vector<uint8_t> &modeSetting,
                               const std::vector<StreamInfo> &infos, StreamSupportType &type) override {
        (void)mode; (void)modeSetting; (void)infos;
        type = DYNAMIC_SUPPORTED;
        return CAM_OK;
    }

    int32_t CreateStreams(const std::vector<StreamInfo> &streamInfos) override {
        std::lock_guard<std::mutex> lk(mtx_);
        for (const auto &si : streamInfos) {
            std::printf("[cam-hdi] CreateStream id=%d %dx%d fmt=%d intent=%d hasBQ=%d\n",
                        si.streamId_, si.width_, si.height_, si.format_, (int)si.intent_,
                        si.bufferQueue_ != nullptr);
            StreamState st;
            st.info = si;
            if (si.bufferQueue_ != nullptr && si.bufferQueue_->producer_ != nullptr) {
                AttachLocked(st, si.bufferQueue_->producer_);
            }
            streams_[si.streamId_] = std::move(st);
        }
        return CAM_OK;
    }

    int32_t ReleaseStreams(const std::vector<int32_t> &streamIds) override {
        {
            std::lock_guard<std::mutex> lk(mtx_);
            activeCaptures_.clear();
            capturing_.store(false);
        }
        if (worker_.joinable()) worker_.join();
        if (g_shm != nullptr) g_shm->cmd_active = 0;

        std::lock_guard<std::mutex> lk(mtx_);
        for (int32_t id : streamIds) {
            std::printf("[cam-hdi] ReleaseStream id=%d\n", id);
            auto it = streams_.find(id);
            if (it != streams_.end()) {
                if (it->second.nativeWindow != nullptr) {
                    OH_NativeWindow_DestroyNativeWindow(it->second.nativeWindow);
                    it->second.nativeWindow = nullptr;
                }
                it->second.surface = nullptr;
                streams_.erase(it);
            }
        }
        return CAM_OK;
    }

    int32_t CommitStreams(OperationMode mode, const std::vector<uint8_t> &modeSetting) override {
        (void)mode; (void)modeSetting;
        std::printf("[cam-hdi] CommitStreams mode=%d\n", (int)mode);
        return CAM_OK;
    }

    int32_t GetStreamAttributes(std::vector<StreamAttribute> &attributes) override {
        std::lock_guard<std::mutex> lk(mtx_);
        for (const auto &kv : streams_) {
            StreamAttribute attr{};
            attr.streamId_ = kv.second.info.streamId_;
            attr.width_ = kv.second.info.width_;
            attr.height_ = kv.second.info.height_;
            attr.overrideFormat_ = kv.second.info.format_ ? kv.second.info.format_ : 22; /* YCRCB_420_SP */
            attr.overrideDataspace_ = kv.second.info.dataspace_;
            attr.producerUsage_ = static_cast<int32_t>(kCamBufUsage);
            attr.producerBufferCount_ = 4;
            attr.maxBatchCaptureCount_ = 1;
            attr.maxCaptureCount_ = 1;
            attributes.push_back(attr);
        }
        return CAM_OK;
    }

    int32_t AttachBufferQueue(int32_t streamId, const sptr<BufferProducerSequenceable> &bufferProducer) override {
        std::lock_guard<std::mutex> lk(mtx_);
        std::printf("[cam-hdi] AttachBufferQueue streamId=%d bp=%p prod=%p\n",
                    streamId, (void *)bufferProducer.GetRefPtr(),
                    bufferProducer ? (void *)bufferProducer->producer_.GetRefPtr() : nullptr);
        auto it = streams_.find(streamId);
        if (it == streams_.end() || bufferProducer == nullptr || bufferProducer->producer_ == nullptr) {
            return INVALID_ARGUMENT;
        }
        AttachLocked(it->second, bufferProducer->producer_);
        return CAM_OK;
    }

    int32_t DetachBufferQueue(int32_t streamId) override {
        std::lock_guard<std::mutex> lk(mtx_);
        std::printf("[cam-hdi] DetachBufferQueue streamId=%d\n", streamId);
        auto it = streams_.find(streamId);
        if (it != streams_.end()) {
            if (it->second.nativeWindow != nullptr) {
                OH_NativeWindow_DestroyNativeWindow(it->second.nativeWindow);
                it->second.nativeWindow = nullptr;
            }
            it->second.surface = nullptr;
        }
        return CAM_OK;
    }

    int32_t Capture(int32_t captureId, const CaptureInfo &info, bool isStreaming) override {
        std::printf("[cam-hdi] Capture id=%d streaming=%d streams=%zu (first=%d)\n",
                    captureId, isStreaming ? 1 : 0, info.streamIds_.size(),
                    info.streamIds_.empty() ? -1 : info.streamIds_[0]);
        if (info.streamIds_.empty()) return INVALID_ARGUMENT;

        int32_t primaryStreamId = info.streamIds_[0];
        uint32_t reqW = 640, reqH = 480;
        {
            std::lock_guard<std::mutex> lk(mtx_);
            auto it = streams_.find(primaryStreamId);
            if (it != streams_.end() && it->second.info.width_ > 0 && it->second.info.height_ > 0) {
                reqW = static_cast<uint32_t>(it->second.info.width_);
                reqH = static_cast<uint32_t>(it->second.info.height_);
            }
        }
        if (reqW > 1920 || reqH > 1080) { reqW = 1280; reqH = 720; }

        if (OpenShm()) {
            g_shm->req_cam_id = camIdx_;
            g_shm->req_width = reqW;
            g_shm->req_height = reqH;
            g_shm->cmd_active = 1;
        }

        if (cb_ != nullptr) {
            cb_->OnCaptureStarted(captureId, info.streamIds_);
        }

        if (isStreaming) {
            bool needStart = false;
            {
                std::lock_guard<std::mutex> lk(mtx_);
                ActiveCapture ac;
                ac.captureId = captureId;
                ac.streamIds = info.streamIds_;
                ac.shutter = info.enableShutterCallback_;
                ac.sent = 0;
                activeCaptures_[captureId] = std::move(ac);
                if (!capturing_.load()) {
                    capturing_.store(true);
                    needStart = true;
                }
            }
            if (needStart) {
                if (worker_.joinable()) worker_.join();
                worker_ = std::thread([this]() { StreamLoop(); });
            }
        } else {
            PushOneFrame(info.streamIds_, captureId, info.enableShutterCallback_);
            if (cb_ != nullptr) {
                std::vector<CaptureEndedInfo> ended;
                for (int32_t sid : info.streamIds_) ended.push_back({ sid, 1 });
                cb_->OnCaptureEnded(captureId, ended);
            }
        }
        return CAM_OK;
    }

    int32_t CancelCapture(int32_t captureId) override {
        std::printf("[cam-hdi] CancelCapture id=%d\n", captureId);
        std::vector<CaptureEndedInfo> ended;
        bool stopWorker = false;
        {
            std::lock_guard<std::mutex> lk(mtx_);
            auto it = activeCaptures_.find(captureId);
            if (it != activeCaptures_.end()) {
                for (int32_t sid : it->second.streamIds) {
                    ended.push_back({ sid, it->second.sent });
                }
                activeCaptures_.erase(it);
            }
            if (activeCaptures_.empty()) {
                capturing_.store(false);
                stopWorker = true;
            }
        }
        if (stopWorker) {
            if (worker_.joinable()) worker_.join();
            if (g_shm != nullptr) g_shm->cmd_active = 0;
        }
        if (!ended.empty() && cb_ != nullptr) {
            cb_->OnCaptureEnded(captureId, ended);
        }
        return CAM_OK;
    }

    int32_t ChangeToOfflineStream(const std::vector<int32_t> &streamIds,
                                  const sptr<IStreamOperatorCallback> &callbackObj,
                                  sptr<IOfflineStreamOperator> &offlineOperator) override {
        (void)streamIds; (void)callbackObj;
        offlineOperator = nullptr;
        return METHOD_NOT_SUPPORTED;
    }

private:
    void AttachLocked(StreamState &st, sptr<IBufferProducer> prod) {
        if (st.nativeWindow != nullptr) {
            OH_NativeWindow_DestroyNativeWindow(st.nativeWindow);
            st.nativeWindow = nullptr;
        }
        st.surface = Surface::CreateSurfaceAsProducer(prod);
        if (st.surface == nullptr) {
            std::printf("[cam-hdi] CreateSurfaceAsProducer FAILED\n");
            return;
        }
        st.nativeWindow = OH_NativeWindow_CreateNativeWindow(&st.surface);
        if (st.nativeWindow == nullptr) {
            std::printf("[cam-hdi] OH_NativeWindow_CreateNativeWindow FAILED\n");
            return;
        }
        int w = st.info.width_ > 0 ? st.info.width_ : 640;
        int h = st.info.height_ > 0 ? st.info.height_ : 480;
        /* Stream 1 (XComponent display preview) uses RGBA_8888 (12) for Mesa/Freedreno render_service;
         * Stream 2+ (ImageReceiver QR analyzer) keeps NV21 (25). */
        int fmt = (st.info.streamId_ == 1 && st.info.intent_ == PREVIEW)
            ? 12 /* GRAPHIC_PIXEL_FMT_RGBA_8888 */
            : (st.info.format_ > 0 ? st.info.format_ : 25);
        OH_NativeWindow_NativeWindowHandleOpt(st.nativeWindow, SET_BUFFER_GEOMETRY, w, h);
        OH_NativeWindow_NativeWindowHandleOpt(st.nativeWindow, SET_FORMAT, fmt);
        OH_NativeWindow_NativeWindowHandleOpt(st.nativeWindow, SET_USAGE, kCamBufUsage);
        std::printf("[cam-hdi] NativeWindow READY stream=%d %dx%d fmt=%d nw=%p\n",
                    st.info.streamId_, w, h, fmt, (void *)st.nativeWindow);
    }

    bool ReadFrameFromShm(std::vector<uint8_t> &buf, uint32_t &outW, uint32_t &outH,
                          uint64_t &lastSeq, uint64_t &outTs) {
        if (g_shm == nullptr || g_shm->magic != PSYCHE_CAM_SHM_MAGIC) return false;
        uint64_t fseq = g_shm->frame_seq;
        if (fseq == 0 || fseq == lastSeq) return false;

        for (int tries = 0; tries < 5; tries++) {
            uint32_t wseq1 = g_shm->write_seq;
            if (wseq1 & 1U) { usleep(1000); continue; }
            __sync_synchronize();
            uint32_t w = g_shm->cur_width;
            uint32_t h = g_shm->cur_height;
            uint32_t sz = w * h * 3U / 2U;
            if (w == 0 || h == 0 || sz > PSYCHE_CAM_MAX_DATA) return false;
            buf.resize(sz);
            std::memcpy(buf.data(), g_shm->data, sz);
            uint64_t ts = g_shm->timestamp_ns;
            uint64_t seq = g_shm->frame_seq;
            __sync_synchronize();
            uint32_t wseq2 = g_shm->write_seq;
            if (wseq1 == wseq2) {
                outW = w; outH = h; outTs = ts; lastSeq = seq;
                return true;
            }
        }
        return false;
    }

    void PushBufferToWindow(StreamState &st, const uint8_t *nv21, uint32_t srcW, uint32_t srcH, uint64_t ts) {
        OHNativeWindow *nw = st.nativeWindow;
        if (nw == nullptr || nv21 == nullptr) return;
        OHNativeWindowBuffer *nwBuf = nullptr;
        int fenceFd = -1;
        int32_t rc = OH_NativeWindow_NativeWindowRequestBuffer(nw, &nwBuf, &fenceFd);
        if (fenceFd >= 0) close(fenceFd);
        if (rc != 0 || nwBuf == nullptr) {
            if (st.pushedCount < 3) {
                std::printf("[cam-hdi] stream=%d RequestBuffer FAILED rc=%d buf=%p\n",
                            st.info.streamId_, rc, (void *)nwBuf);
                st.pushedCount++;
            }
            return;
        }

        BufferHandle *bh = OH_NativeWindow_GetBufferHandleFromNative(nwBuf);
        if (bh != nullptr && bh->fd >= 0 && bh->size > 0) {
            struct dma_buf_sync sync_start = { DMA_BUF_SYNC_START | DMA_BUF_SYNC_WRITE };
            ioctl(bh->fd, DMA_BUF_IOCTL_SYNC, &sync_start);
            void *va = mmap(nullptr, static_cast<size_t>(bh->size), PROT_READ | PROT_WRITE, MAP_SHARED, bh->fd, 0);
            if (va != MAP_FAILED && va != nullptr) {
                uint8_t *dst = static_cast<uint8_t *>(va);
                uint32_t dstW = bh->width > 0 ? static_cast<uint32_t>(bh->width) : srcW;
                uint32_t dstH = bh->height > 0 ? static_cast<uint32_t>(bh->height) : srcH;
                uint32_t stride = bh->stride > 0 ? static_cast<uint32_t>(bh->stride) : dstW;
                uint32_t copyW = dstW < srcW ? dstW : srcW;
                uint32_t copyH = dstH < srcH ? dstH : srcH;

                if (bh->format == 12 /* RGBA_8888 */) {
                    const uint8_t *srcUV = nv21 + static_cast<size_t>(srcW) * srcH;
                    for (uint32_t r = 0; r < copyH; r++) {
                        const uint8_t *yRow = nv21 + static_cast<size_t>(r) * srcW;
                        const uint8_t *vuRow = srcUV + static_cast<size_t>(r >> 1) * srcW;
                        uint8_t *dRow = dst + static_cast<size_t>(r) * stride;
                        for (uint32_t c = 0; c < copyW; c++) {
                            int y = static_cast<int>(yRow[c]);
                            int v = static_cast<int>(vuRow[(c & ~1U)]) - 128;
                            int u = static_cast<int>(vuRow[(c & ~1U) + 1]) - 128;
                            int rr = y + ((359 * v) >> 8);
                            int gg = y - ((88 * u + 183 * v) >> 8);
                            int bb = y + ((454 * u) >> 8);
                            dRow[c * 4 + 0] = static_cast<uint8_t>(rr < 0 ? 0 : (rr > 255 ? 255 : rr));
                            dRow[c * 4 + 1] = static_cast<uint8_t>(gg < 0 ? 0 : (gg > 255 ? 255 : gg));
                            dRow[c * 4 + 2] = static_cast<uint8_t>(bb < 0 ? 0 : (bb > 255 ? 255 : bb));
                            dRow[c * 4 + 3] = 255;
                        }
                    }
                } else {
                    /* Y plane */
                    for (uint32_t r = 0; r < copyH; r++) {
                        std::memcpy(dst + static_cast<size_t>(r) * stride,
                                    nv21 + static_cast<size_t>(r) * srcW, copyW);
                    }
                    /* UV plane (NV21) */
                    const uint8_t *srcUV = nv21 + static_cast<size_t>(srcW) * srcH;
                    uint8_t *dstUV = dst + static_cast<size_t>(stride) * dstH;
                    uint32_t uvH = copyH / 2;
                    if (static_cast<size_t>(stride) * dstH + static_cast<size_t>(stride) * uvH <= static_cast<size_t>(bh->size)) {
                        for (uint32_t r = 0; r < uvH; r++) {
                            std::memcpy(dstUV + static_cast<size_t>(r) * stride,
                                        srcUV + static_cast<size_t>(r) * srcW, copyW);
                        }
                    }
                }
                munmap(va, static_cast<size_t>(bh->size));
            }
            struct dma_buf_sync sync_end = { DMA_BUF_SYNC_END | DMA_BUF_SYNC_WRITE };
            ioctl(bh->fd, DMA_BUF_IOCTL_SYNC, &sync_end);
        }
        (void)ts;
        Region region{};
        region.rects = nullptr;
        region.rectNumber = 0;
        int32_t frc = OH_NativeWindow_NativeWindowFlushBuffer(nw, nwBuf, -1, region);
        if (st.pushedCount == 0) {
            std::printf("[cam-hdi] stream=%d FIRST_FLUSH frc=%d bh[w=%d h=%d stride=%d fmt=%d size=%d usage=0x%llx]\n",
                        st.info.streamId_, frc,
                        bh ? bh->width : -1, bh ? bh->height : -1,
                        bh ? bh->stride : -1, bh ? bh->format : -1,
                        bh ? bh->size : -1,
                        bh ? (unsigned long long)bh->usage : 0ULL);
        }
        st.pushedCount++;
    }

    void PushOneFrame(const std::vector<int32_t> &sids, int32_t captureId, bool shutter) {
        std::vector<uint8_t> frame;
        uint32_t fw = 0, fh = 0;
        uint64_t ts = 0, seq = 0;
        for (int i = 0; i < 40; i++) {
            if (ReadFrameFromShm(frame, fw, fh, seq, ts)) break;
            usleep(25000);
        }
        if (frame.empty()) return;
        std::lock_guard<std::mutex> lk(mtx_);
        for (int32_t sid : sids) {
            auto it = streams_.find(sid);
            if (it != streams_.end() && it->second.nativeWindow != nullptr) {
                PushBufferToWindow(it->second, frame.data(), fw, fh, ts);
            }
        }
        if (shutter && cb_ != nullptr) {
            cb_->OnFrameShutter(captureId, sids, static_cast<int64_t>(ts));
        }
    }

    void StreamLoop() {
        std::vector<uint8_t> frame;
        uint64_t lastSeq = 0;
        int32_t total = 0;
        std::printf("[cam-hdi] StreamLoop START\n");
        while (capturing_.load() && !g_stopping) {
            uint32_t fw = 0, fh = 0;
            uint64_t ts = 0;
            if (!ReadFrameFromShm(frame, fw, fh, lastSeq, ts)) {
                usleep(8000);
                continue;
            }
            std::vector<std::pair<int32_t, std::vector<int32_t>>> shutters;
            {
                std::lock_guard<std::mutex> lk(mtx_);
                for (auto &ckv : activeCaptures_) {
                    auto &ac = ckv.second;
                    for (int32_t sid : ac.streamIds) {
                        auto it = streams_.find(sid);
                        if (it != streams_.end() && it->second.nativeWindow != nullptr) {
                            PushBufferToWindow(it->second, frame.data(), fw, fh, ts);
                        }
                    }
                    ac.sent++;
                    if (ac.shutter) {
                        shutters.push_back({ ac.captureId, ac.streamIds });
                    }
                }
            }
            total++;
            if (total == 1 || (total % 60) == 0) {
                std::printf("[cam-hdi] StreamLoop pushed frame #%d (%ux%u) to %zu captures\n",
                            total, fw, fh, activeCaptures_.size());
            }
            if (cb_ != nullptr) {
                for (const auto &sh : shutters) {
                    cb_->OnFrameShutter(sh.first, sh.second, static_cast<int64_t>(ts));
                }
            }
        }
        std::printf("[cam-hdi] StreamLoop STOP total=%d\n", total);
    }

    sptr<IStreamOperatorCallback> cb_;
    uint32_t camIdx_ = 0;
    std::mutex mtx_;
    std::map<int32_t, StreamState> streams_;
    std::map<int32_t, ActiveCapture> activeCaptures_;
    std::atomic<bool> capturing_{false};
    std::thread worker_;
};

class PsycheCameraDevice : public ICameraDevice {
public:
    PsycheCameraDevice(const sptr<ICameraDeviceCallback> &cb, uint32_t camIdx)
        : cb_(cb), camIdx_(camIdx) {}
    ~PsycheCameraDevice() override { Close(); }

    int32_t GetStreamOperator(const sptr<IStreamOperatorCallback> &callbackObj,
                              sptr<IStreamOperator> &streamOperator) override {
        std::printf("[cam-hdi] GetStreamOperator camIdx=%u\n", camIdx_);
        if (op_ == nullptr) {
            op_ = new PsycheStreamOperator(callbackObj, camIdx_);
        }
        streamOperator = op_;
        return CAM_OK;
    }

    int32_t UpdateSettings(const std::vector<uint8_t> &settings) override {
        (void)settings;
        return CAM_OK;
    }

    int32_t SetResultMode(ResultCallbackMode mode) override {
        (void)mode;
        return CAM_OK;
    }

    int32_t GetEnabledResults(std::vector<int32_t> &results) override {
        results = enabledResults_;
        return CAM_OK;
    }

    int32_t EnableResult(const std::vector<int32_t> &results) override {
        enabledResults_ = results;
        return CAM_OK;
    }

    int32_t DisableResult(const std::vector<int32_t> &results) override {
        (void)results;
        enabledResults_.clear();
        return CAM_OK;
    }

    int32_t Close() override {
        std::printf("[cam-hdi] CameraDevice::Close\n");
        if (op_ != nullptr) {
            op_->StopAll();
            op_ = nullptr;
        }
        return CAM_OK;
    }

private:
    sptr<ICameraDeviceCallback> cb_;
    uint32_t camIdx_ = 0;
    sptr<PsycheStreamOperator> op_;
    std::vector<int32_t> enabledResults_;
};

class PsycheCameraHost : public ICameraHost {
public:
    PsycheCameraHost()
        : abilityBack_(BuildCameraAbility(false)),
          abilityFront_(BuildCameraAbility(true)) {}

    int32_t SetCallback(const sptr<ICameraHostCallback> &callbackObj) override {
        std::printf("[cam-hdi] SetCallback cb=%p\n", (void *)callbackObj.GetRefPtr());
        cb_ = callbackObj;
        return CAM_OK;
    }

    int32_t GetCameraIds(std::vector<std::string> &cameraIds) override {
        cameraIds = { CAMERA_ID_BACK, CAMERA_ID_FRONT };
        std::printf("[cam-hdi] GetCameraIds -> [%s, %s]\n", CAMERA_ID_BACK, CAMERA_ID_FRONT);
        return CAM_OK;
    }

    int32_t GetCameraAbility(const std::string &cameraId, std::vector<uint8_t> &cameraAbility) override {
        if (cameraId == CAMERA_ID_BACK) {
            std::printf("[cam-hdi] GetCameraAbility(%s) -> %zu bytes\n", cameraId.c_str(), abilityBack_.size());
            cameraAbility = abilityBack_;
            return CAM_OK;
        }
        if (cameraId == CAMERA_ID_FRONT) {
            std::printf("[cam-hdi] GetCameraAbility(%s) -> %zu bytes\n", cameraId.c_str(), abilityFront_.size());
            cameraAbility = abilityFront_;
            return CAM_OK;
        }
        return INVALID_ARGUMENT;
    }

    int32_t OpenCamera(const std::string &cameraId, const sptr<ICameraDeviceCallback> &callbackObj,
                       sptr<ICameraDevice> &device) override {
        std::printf("[cam-hdi] OpenCamera(%s)\n", cameraId.c_str());
        uint32_t camIdx = 0;
        if (cameraId == CAMERA_ID_BACK) camIdx = 0;
        else if (cameraId == CAMERA_ID_FRONT) camIdx = 1;
        else return INVALID_ARGUMENT;
        if (activeDev_ != nullptr) {
            activeDev_->Close();
            activeDev_ = nullptr;
        }
        activeDev_ = new PsycheCameraDevice(callbackObj, camIdx);
        device = activeDev_;
        return CAM_OK;
    }

    int32_t SetFlashlight(const std::string &cameraId, bool isEnable) override {
        (void)cameraId; (void)isEnable;
        return METHOD_NOT_SUPPORTED;
    }

private:
    sptr<ICameraHostCallback> cb_;
    sptr<PsycheCameraDevice> activeDev_;
    std::vector<uint8_t> abilityBack_;
    std::vector<uint8_t> abilityFront_;
};

struct RegistryApi {
    HdfRemoteService *(*getRemote)(int32_t) = nullptr;
    bool (*setDesc)(HdfRemoteService *, const char *) = nullptr;
    bool (*writeToken)(HdfRemoteService *, HdfSBuf *) = nullptr;
    HdfSBuf *(*obtain)(HdfSbufType) = nullptr;
    void (*recycle)(HdfSBuf *) = nullptr;
    bool (*writeString)(HdfSBuf *, const char *) = nullptr;
    bool (*writeU16)(HdfSBuf *, uint16_t) = nullptr;
    bool (*writeU32)(HdfSBuf *, uint32_t) = nullptr;
    int32_t (*toParcel)(HdfSBuf *, MessageParcel **) = nullptr;

    bool Load(void *lib) {
#define LOAD_SYM(m, s) *reinterpret_cast<void **>(&(m)) = dlsym(lib, s); if ((m) == nullptr) return false
        LOAD_SYM(getRemote, "HdfRemoteServiceGet");
        LOAD_SYM(setDesc, "HdfRemoteServiceSetInterfaceDesc");
        LOAD_SYM(writeToken, "HdfRemoteServiceWriteInterfaceToken");
        LOAD_SYM(obtain, "HdfSbufTypedObtain");
        LOAD_SYM(recycle, "HdfSbufRecycle");
        LOAD_SYM(writeString, "HdfSbufWriteString");
        LOAD_SYM(writeU16, "HdfSbufWriteUint16");
        LOAD_SYM(writeU32, "HdfSbufWriteUint32");
        LOAD_SYM(toParcel, "SbufToParcel");
#undef LOAD_SYM
        return true;
    }

    int32_t Publish(HdfRemoteService *registry, const sptr<IRemoteObject> &stub) {
        HdfSBuf *data = obtain(SBUF_IPC);
        HdfSBuf *reply = obtain(SBUF_IPC);
        MessageParcel *parcel = nullptr;
        bool valid = data != nullptr && reply != nullptr && writeToken(registry, data) &&
            writeString(data, SERVICE_NAME) && writeU16(data, DEVICE_CLASS_CAMERA) &&
            writeU32(data, 0) && toParcel(data, &parcel) == 0 && parcel != nullptr &&
            parcel->WriteRemoteObject(stub) && writeString(data, "") &&
            writeString(data, SERVICE_DESCRIPTOR);
        int32_t rc = valid ? registry->dispatcher->Dispatch(registry, 1, data, reply) : HDF_FAILURE;
        if (data != nullptr) recycle(data);
        if (reply != nullptr) recycle(reply);
        return rc;
    }

    int32_t Unpublish(HdfRemoteService *registry) {
        HdfSBuf *data = obtain(SBUF_IPC);
        HdfSBuf *reply = obtain(SBUF_IPC);
        bool valid = data != nullptr && reply != nullptr && writeToken(registry, data) &&
            writeString(data, SERVICE_NAME);
        int32_t rc = valid ? registry->dispatcher->Dispatch(registry, 8, data, reply) : HDF_FAILURE;
        if (data != nullptr) recycle(data);
        if (reply != nullptr) recycle(reply);
        return rc;
    }
};

} // namespace

int main() {
    setvbuf(stdout, nullptr, _IONBF, 0);
    if (sem_init(&g_stopWake, 0, 0) != 0) return 12;
    struct sigaction act{};
    act.sa_handler = StopSignal;
    sigemptyset(&act.sa_mask);
    sigaction(SIGTERM, &act, nullptr);
    sigaction(SIGINT, &act, nullptr);

    /* Ensure libsurface.z.so registers surf.IBufferProducer broker */
    void *surfLib = dlopen("/system/lib64/chipset-sdk-sp/libsurface.z.so", RTLD_NOW | RTLD_GLOBAL);
    std::printf("CAMERA_HDI_SURFACE_LIB loaded=%d\n", surfLib != nullptr);

    void *hdfLib = dlopen("/system/lib64/chipset-pub-sdk/libhdf_ipc_adapter.z.so", RTLD_NOW | RTLD_GLOBAL);
    void *hdfUtils = dlopen("/system/lib64/chipset-pub-sdk/libhdf_utils.z.so", RTLD_NOW | RTLD_GLOBAL);
    (void)hdfLib; (void)hdfUtils;

    RegistryApi api;
    if (!api.Load(RTLD_DEFAULT)) {
        std::puts("CAMERA_HDI_SYMBOLS_READY=0");
        return 4;
    }

    OpenShm();
    sptr<ICameraHost> host = new PsycheCameraHost();
    sptr<IRemoteObject> stub = new CameraHostStub(host);

    auto registry = api.getRemote(5100);
    if (registry == nullptr || !api.setDesc(registry, "HDI.IServiceManager.V1_0")) {
        std::puts("CAMERA_HDI_REGISTRY_FAILED");
        return 7;
    }
    int32_t rc = api.Publish(registry, stub);
    std::printf("CAMERA_HDI_PUBLISH rc=%d service=%s uid=%u\n", rc, SERVICE_NAME, getuid());
    if (rc != HDF_SUCCESS) return 8;

    while (!g_stopping) {
        if (sem_wait(&g_stopWake) != 0 && errno != EINTR) break;
    }
    api.Unpublish(registry);
    if (g_shm != nullptr) g_shm->cmd_active = 0;
    _exit(0);
}
