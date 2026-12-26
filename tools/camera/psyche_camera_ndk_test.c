#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>
#include <ohcamera/camera.h>
#include <ohcamera/camera_manager.h>
#include <ohcamera/camera_input.h>
#include <ohcamera/capture_session.h>
#include <ohcamera/preview_output.h>

static void on_cam_err(const Camera_Input *in, Camera_ErrorCode err) {
    (void)in;
    printf("[ndk-cam] CameraInput error=%d\n", err);
}

int main(void) {
    setvbuf(stdout, NULL, _IONBF, 0);
    Camera_Manager *mgr = NULL;
    Camera_ErrorCode rc = OH_Camera_GetCameraManager(&mgr);
    printf("[ndk-cam] GetCameraManager rc=%d mgr=%p\n", rc, (void *)mgr);
    if (rc != CAMERA_OK || !mgr) return 1;

    Camera_Device *devs = NULL;
    uint32_t count = 0;
    rc = OH_CameraManager_GetSupportedCameras(mgr, &devs, &count);
    printf("[ndk-cam] GetSupportedCameras rc=%d count=%u\n", rc, count);
    if (rc != CAMERA_OK || count == 0 || !devs) return 2;

    for (uint32_t i = 0; i < count; i++) {
        printf("  cam[%u]: id='%s' pos=%d type=%d conn=%d\n",
               i, devs[i].cameraId ? devs[i].cameraId : "",
               devs[i].cameraPosition, devs[i].cameraType, devs[i].connectionType);
    }

    Camera_OutputCapability *cap = NULL;
    rc = OH_CameraManager_GetSupportedCameraOutputCapability(mgr, &devs[0], &cap);
    printf("[ndk-cam] GetOutputCapability rc=%d cap=%p\n", rc, (void *)cap);
    if (rc == CAMERA_OK && cap) {
        printf("  previewProfiles=%u photoProfiles=%u videoProfiles=%u\n",
               cap->previewProfilesSize, cap->photoProfilesSize, cap->videoProfilesSize);
        for (uint32_t i = 0; i < cap->previewProfilesSize && i < 6; i++) {
            printf("    preview[%u]: fmt=%d %ux%u\n", i,
                   cap->previewProfiles[i]->format,
                   cap->previewProfiles[i]->size.width,
                   cap->previewProfiles[i]->size.height);
        }
    }

    Camera_Input *input = NULL;
    rc = OH_CameraManager_CreateCameraInput(mgr, &devs[0], &input);
    printf("[ndk-cam] CreateCameraInput rc=%d input=%p\n", rc, (void *)input);
    if (rc == CAMERA_OK && input) {
        CameraInput_Callbacks cbs = { on_cam_err };
        OH_CameraInput_RegisterCallback(input, &cbs);
        rc = OH_CameraInput_Open(input);
        printf("[ndk-cam] CameraInput_Open rc=%d\n", rc);
        usleep(300000);
        OH_CameraInput_Close(input);
        OH_CameraInput_Release(input);
    }
    return 0;
}
