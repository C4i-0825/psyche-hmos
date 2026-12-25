/*
 * psyche_avcenc_openh264.cpp
 *
 * OpenH264-backed implementation of HarmonyOS NEXT's libavcenc_ohos.z.so
 * software H.264/AVC encoder plugin for /system/lib64/libavc_encoder.z.so.
 *
 * Exported C ABI (matched by AvcEncoder::AvcFuncMatch):
 *   int32_t InitEncoder(void **handle, const TagAvcEncInitParam *param);
 *   int32_t EncodeProcess(void *handle, const TagAvcEncInArgs *inArgs,
 *                         TagAvcEncOutArgs *outArgs);
 *   int32_t ReleaseEncoder(void *handle);
 */

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <new>

#include "wels/codec_api.h"
#include "wels/codec_app_def.h"
#include "wels/codec_def.h"

namespace {

struct TagAvcEncInitParam {
    uint32_t channelId;  // 0
    uint32_t pad0;       // 4
    void *logFunc;       // 8
    int32_t width;       // 16
    int32_t height;      // 20
    int32_t rcMode;      // 24
    int32_t fps;         // 28
    int32_t bitrate;     // 32
    int32_t gop;         // 36
    int32_t field40;     // 40
    int32_t field44;     // 44
    int32_t field48;     // 48
    int32_t field52;     // 52
    uint8_t color[4];    // 56..59
    int32_t level;       // 60
    int32_t profile;     // 64
};

struct TagAvcEncInArgs {
    int32_t mode;        // 0
    int32_t pad0;        // 4
    int64_t pts;         // 8
    uint8_t *plane[4];   // 16, 24, 32, 40 (Y, U, V, unused)
    int32_t width[4];    // 48, 52, 56, 60
    int32_t height[4];   // 64, 68, 72, 76
    int32_t stride[4];   // 80, 84, 88, 92
    int32_t bitrate;     // 96 (dynamic target bitrate in bps)
    int32_t forceIdr;    // 100
};

struct TagAvcEncOutArgs {
    int32_t frameType;   // 0: 2=CODEC_DATA (flags=8), 1=P-frame (flags=0), 3=SYNC_FRAME/IDR (flags=2)
    int32_t pad0;        // 4
    uint8_t *outBuf;     // 8
    int32_t outBufSize;  // 16
    int32_t outDataLen;  // 20
    int64_t pts;         // 24
};

static_assert(sizeof(TagAvcEncInitParam) == 72, "TagAvcEncInitParam size mismatch");
static_assert(offsetof(TagAvcEncInitParam, width) == 16, "width offset mismatch");
static_assert(offsetof(TagAvcEncInitParam, profile) == 64, "profile offset mismatch");
static_assert(sizeof(TagAvcEncInArgs) == 104, "TagAvcEncInArgs size mismatch");
static_assert(offsetof(TagAvcEncInArgs, forceIdr) == 100, "forceIdr offset mismatch");
static_assert(sizeof(TagAvcEncOutArgs) == 32, "TagAvcEncOutArgs size mismatch");
static_assert(offsetof(TagAvcEncOutArgs, pts) == 24, "pts offset mismatch");

struct AvcEncCtx {
    ISVCEncoder *encoder = nullptr;
    int32_t width = 0;
    int32_t height = 0;
    int32_t bitrate = 4000000;
    bool sentHeader = false;
    uint64_t frameCount = 0;
};

int32_t ClampBitrate(int32_t br) {
    if (br <= 0) {
        return 4000000;
    }
    if (br < 50000) {
        br *= 1000;
    }
    if (br < 500000) {
        return 500000;
    }
    if (br > 20000000) {
        return 20000000;
    }
    return br;
}

int32_t CopyBitstream(const SFrameBSInfo &info, uint8_t *dst, int32_t dstCap,
                      bool skipParamSets) {
    int32_t total = 0;
    for (int i = 0; i < info.iLayerNum; ++i) {
        const SLayerBSInfo &layer = info.sLayerInfo[i];
        const uint8_t *p = layer.pBsBuf;
        for (int j = 0; j < layer.iNalCount; ++j) {
            int32_t nalLen = layer.pNalLengthInByte[j];
            if (nalLen <= 0) {
                continue;
            }
            if (skipParamSets && nalLen >= 5) {
                int sc = (p[0] == 0 && p[1] == 0 && p[2] == 0 && p[3] == 1) ? 4
                       : (p[0] == 0 && p[1] == 0 && p[2] == 1) ? 3 : 0;
                if (sc > 0) {
                    uint8_t nalType = p[sc] & 0x1F;
                    if (nalType == 7 || nalType == 8) {
                        p += nalLen;
                        continue;
                    }
                }
            }
            if (total + nalLen > dstCap) {
                return -1;
            }
            std::memcpy(dst + total, p, static_cast<size_t>(nalLen));
            total += nalLen;
            p += nalLen;
        }
    }
    return total;
}

}  // namespace

extern "C" {

__attribute__((visibility("default")))
int32_t InitEncoder(void **handle, const TagAvcEncInitParam *param) {
    if (handle == nullptr || param == nullptr) {
        return -1;
    }
    *handle = nullptr;

    if (param->width <= 0 || param->height <= 0) {
        return -2;
    }

    ISVCEncoder *enc = nullptr;
    if (WelsCreateSVCEncoder(&enc) != 0 || enc == nullptr) {
        return -3;
    }

    SEncParamExt ext;
    std::memset(&ext, 0, sizeof(ext));
    if (enc->GetDefaultParams(&ext) != 0) {
        WelsDestroySVCEncoder(enc);
        return -4;
    }

    int32_t width = param->width & ~1;
    int32_t height = param->height & ~1;
    float fps = (param->fps > 0 && param->fps <= 120) ? static_cast<float>(param->fps) : 30.0f;
    int32_t bitrate = ClampBitrate(param->bitrate);

    uint32_t intraPeriod = 60;
    if (param->gop > 0 && param->gop <= 600) {
        intraPeriod = static_cast<uint32_t>(param->gop);
    }

    ext.iUsageType = CAMERA_VIDEO_REAL_TIME;
    ext.iPicWidth = width;
    ext.iPicHeight = height;
    ext.fMaxFrameRate = fps;
    ext.iTargetBitrate = bitrate;
    ext.iMaxBitrate = bitrate * 2;
    ext.iRCMode = RC_BITRATE_MODE;
    ext.iComplexityMode = LOW_COMPLEXITY;
    ext.uiIntraPeriod = intraPeriod;
    ext.iNumRefFrame = 1;
    ext.eSpsPpsIdStrategy = CONSTANT_ID;
    ext.bPrefixNalAddingCtrl = false;
    ext.bEnableSSEI = false;
    ext.bEnableFrameSkip = false;
    ext.bEnableDenoise = false;
    ext.bEnableBackgroundDetection = false;
    ext.bEnableAdaptiveQuant = false;
    ext.bEnableSceneChangeDetect = false;
    ext.bEnableLongTermReference = false;
    ext.iLoopFilterDisableIdc = 0;
    ext.iMultipleThreadIdc = 6;
    ext.iSpatialLayerNum = 1;

    SSpatialLayerConfig &layer = ext.sSpatialLayers[0];
    layer.iVideoWidth = width;
    layer.iVideoHeight = height;
    layer.fFrameRate = fps;
    layer.iSpatialBitrate = bitrate;
    layer.iMaxSpatialBitrate = bitrate * 2;
    layer.uiProfileIdc = PRO_BASELINE;
    layer.uiLevelIdc = LEVEL_5_1;
    layer.sSliceArgument.uiSliceMode = SM_SINGLE_SLICE;

    int logLevel = WELS_LOG_QUIET;
    enc->SetOption(ENCODER_OPTION_TRACE_LEVEL, &logLevel);

    if (enc->InitializeExt(&ext) != cmResultSuccess) {
        WelsDestroySVCEncoder(enc);
        return -5;
    }

    int videoFormat = videoFormatI420;
    enc->SetOption(ENCODER_OPTION_DATAFORMAT, &videoFormat);

    AvcEncCtx *ctx = new (std::nothrow) AvcEncCtx();
    if (ctx == nullptr) {
        enc->Uninitialize();
        WelsDestroySVCEncoder(enc);
        return -6;
    }
    ctx->encoder = enc;
    ctx->width = width;
    ctx->height = height;
    ctx->bitrate = bitrate;
    ctx->sentHeader = false;
    ctx->frameCount = 0;

    *handle = ctx;
    return 0;
}

__attribute__((visibility("default")))
int32_t EncodeProcess(void *handle, const TagAvcEncInArgs *inArgs,
                      TagAvcEncOutArgs *outArgs) {
    if (handle == nullptr || inArgs == nullptr || outArgs == nullptr) {
        return -1;
    }
    AvcEncCtx *ctx = static_cast<AvcEncCtx *>(handle);
    if (ctx->encoder == nullptr || outArgs->outBuf == nullptr || outArgs->outBufSize <= 0) {
        return -2;
    }

    // Header (SPS/PPS) request or EOS tailer: caller passes zeroed TagAvcEncInArgs.
    if (inArgs->plane[0] == nullptr) {
        if (!ctx->sentHeader) {
            SFrameBSInfo bsInfo;
            std::memset(&bsInfo, 0, sizeof(bsInfo));
            int ret = ctx->encoder->EncodeParameterSets(&bsInfo);
            if (ret != cmResultSuccess) {
                return -10;
            }
            int32_t len = CopyBitstream(bsInfo, outArgs->outBuf, outArgs->outBufSize, false);
            if (len < 0) {
                return -11;
            }
            outArgs->frameType = 2;  // CODEC_DATA (flags = 8 = AVCODEC_BUFFER_FLAGS_CODEC_DATA)
            outArgs->outDataLen = len;
            outArgs->pts = 0;
            ctx->sentHeader = true;
            return 0;
        }
        // Tailer / EOS flush
        outArgs->frameType = 1;
        outArgs->outDataLen = 0;
        outArgs->pts = 0;
        return 0;
    }

    if (inArgs->bitrate > 0) {
        int32_t newBr = ClampBitrate(inArgs->bitrate);
        if (newBr != ctx->bitrate) {
            SBitrateInfo brInfo;
            brInfo.iLayer = SPATIAL_LAYER_ALL;
            brInfo.iBitrate = newBr;
            ctx->encoder->SetOption(ENCODER_OPTION_BITRATE, &brInfo);
            ctx->bitrate = newBr;
        }
    }

    if (inArgs->forceIdr != 0 || ctx->frameCount == 0) {
        ctx->encoder->ForceIntraFrame(true);
    }

    SSourcePicture pic;
    std::memset(&pic, 0, sizeof(pic));
    pic.iColorFormat = videoFormatI420;
    pic.iPicWidth = (inArgs->width[0] > 0) ? (inArgs->width[0] & ~1) : ctx->width;
    pic.iPicHeight = (inArgs->height[0] > 0) ? (inArgs->height[0] & ~1) : ctx->height;
    pic.iStride[0] = (inArgs->stride[0] > 0) ? inArgs->stride[0] : pic.iPicWidth;
    pic.iStride[1] = (inArgs->stride[1] > 0) ? inArgs->stride[1] : (pic.iStride[0] >> 1);
    pic.iStride[2] = (inArgs->stride[2] > 0) ? inArgs->stride[2] : (pic.iStride[0] >> 1);
    pic.pData[0] = inArgs->plane[0];
    pic.pData[1] = inArgs->plane[1];
    pic.pData[2] = inArgs->plane[2];
    pic.uiTimeStamp = inArgs->pts;

    SFrameBSInfo bsInfo;
    std::memset(&bsInfo, 0, sizeof(bsInfo));
    int ret = ctx->encoder->EncodeFrame(&pic, &bsInfo);
    if (ret != cmResultSuccess) {
        return -20;
    }

    ctx->frameCount++;
    outArgs->pts = inArgs->pts;

    if (bsInfo.eFrameType == videoFrameTypeSkip || bsInfo.iLayerNum <= 0) {
        outArgs->frameType = 1;
        outArgs->outDataLen = 0;
        return 0;
    }

    int32_t len = CopyBitstream(bsInfo, outArgs->outBuf, outArgs->outBufSize, true);
    if (len < 0) {
        return -21;
    }
    outArgs->outDataLen = len;
    if (bsInfo.eFrameType == videoFrameTypeIDR || bsInfo.eFrameType == videoFrameTypeI) {
        outArgs->frameType = 3;  // SYNC_FRAME (flags = 2 = AVCODEC_BUFFER_FLAGS_SYNC_FRAME)
    } else {
        outArgs->frameType = 1;  // Normal P-frame (flags = 0 = AVCODEC_BUFFER_FLAGS_NONE)
    }
    return 0;
}

__attribute__((visibility("default")))
int32_t ReleaseEncoder(void *handle) {
    if (handle == nullptr) {
        return 0;
    }
    AvcEncCtx *ctx = static_cast<AvcEncCtx *>(handle);
    if (ctx->encoder != nullptr) {
        ctx->encoder->Uninitialize();
        WelsDestroySVCEncoder(ctx->encoder);
        ctx->encoder = nullptr;
    }
    delete ctx;
    return 0;
}

}  // extern "C"
